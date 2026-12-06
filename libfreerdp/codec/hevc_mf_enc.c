/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * HEVC 4:2:0 8-bit and H.264 encoding with a Media Foundation hardware encoder (Windows)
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

/* The same asynchronous hardware MFT handling as av1_mf.c (the NVIDIA AV1 Encoder MFT), for the
 * GPU's HEVC and H.264 encoders: settings before the media types, NV12 in system memory, one
 * access unit out per frame. The codec is the output subtype, its profile and its NAL unit types;
 * the rest is the same. */

/* before any header that pulls in the COM interfaces */
#ifndef COBJMACROS
#define COBJMACROS
#endif

#include <stdlib.h>
#include <string.h>

#include <winpr/assert.h>
#include <winpr/library.h>
#include <winpr/sysinfo.h>
#include <winpr/synch.h>
#include <winpr/wlog.h>
#include <freerdp/types.h>

#include <windows.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mftransform.h>
#include <strmif.h>
#include <dxgi.h>

#include "dxgi_adapters.h"
#include "hevc_mf_enc.h"

/* the GUIDs, spelled out (like h264_mf.c, av1_mf.c) so no Media Foundation import library is
 * needed: mfplat.dll is loaded at run time, Windows N editions have none */
static const GUID sMFT_CATEGORY_VIDEO_ENCODER = {
	0xf79eac7d, 0xe545, 0x4387, { 0xbd, 0xee, 0xd6, 0x47, 0xd7, 0xbd, 0xe4, 0x2a }
};
static const GUID sMFMediaType_Video = {
	0x73646976, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 }
};
/* the adapter an MFT works on (MFTEnum2), a LUID blob; mfapi.h, not in mingw's */
static const GUID sMFT_ENUM_ADAPTER_LUID = {
	0x1d39518c, 0xe220, 0x4da8, { 0xa0, 0x7f, 0xba, 0x17, 0x25, 0x52, 0xd6, 0xb1 }
};
static const GUID sMFVideoFormat_H264 = {
	0x34363248, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 } /* 'H264' */
};
static const GUID sMFVideoFormat_HEVC = { /* 'HEVC' */
	                                      0x43564548,
	                                      0x0000,
	                                      0x0010,
	                                      { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 }
};
static const GUID sMFVideoFormat_NV12 = {
	0x3231564e, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 }
};
/* 'AYUV': one packed plane, V U Y A bytes, full colour (DXGI_FORMAT_AYUV) */
static const GUID sMFVideoFormat_AYUV = {
	0x56555941, 0x0000, 0x0010, { 0x80, 0x00, 0x00, 0xaa, 0x00, 0x38, 0x9b, 0x71 }
};
static const GUID sMF_MT_MAJOR_TYPE = {
	0x48eba18e, 0xf8c9, 0x4687, { 0xbf, 0x11, 0x0a, 0x74, 0xc9, 0xf9, 0x6a, 0x8f }
};
static const GUID sMF_MT_SUBTYPE = {
	0xf7e34c9a, 0x42e8, 0x4714, { 0xb7, 0x4b, 0xcb, 0x29, 0xd7, 0x2c, 0x35, 0xe5 }
};
static const GUID sMF_MT_FRAME_SIZE = {
	0x1652c33d, 0xd6b2, 0x4012, { 0xb8, 0x34, 0x72, 0x03, 0x08, 0x49, 0xa3, 0x7d }
};
static const GUID sMF_MT_FRAME_RATE = {
	0xc459a2e8, 0x3d2c, 0x4e44, { 0xb1, 0x32, 0xfe, 0xe5, 0x15, 0x6c, 0x7b, 0xb0 }
};
static const GUID sMF_MT_PIXEL_ASPECT_RATIO = {
	0xc6376a1e, 0x8d0a, 0x4027, { 0xbe, 0x45, 0x6d, 0x9a, 0x0a, 0xd3, 0x9b, 0xb6 }
};
static const GUID sMF_MT_INTERLACE_MODE = {
	0xe2724bb8, 0xe676, 0x4806, { 0xb4, 0xb2, 0xa8, 0xd6, 0xef, 0xb4, 0x4c, 0xcd }
};
static const GUID sMF_MT_AVG_BITRATE = {
	0x20332624, 0xfb0d, 0x4d9e, { 0xbd, 0x0d, 0xcb, 0xf6, 0x78, 0x6c, 0x10, 0x2e }
};
static const GUID sMF_MT_DEFAULT_STRIDE = {
	0x644b4e48, 0x1e02, 0x4516, { 0xb0, 0xeb, 0xc0, 0x1c, 0xa9, 0xd4, 0x9a, 0xc6 }
};
static const GUID sMF_MT_MPEG_SEQUENCE_HEADER = {
	0x3c036de7, 0x3ad0, 0x4c9e, { 0x92, 0x16, 0xee, 0x6d, 0x6a, 0xc2, 0x1c, 0xb3 }
};
static const GUID sMF_MT_MPEG2_PROFILE = {
	0xad76a80b, 0x2d5c, 0x4e0b, { 0xb3, 0x75, 0x64, 0xe5, 0x20, 0x13, 0x70, 0x36 }
};
static const GUID sMF_MT_VIDEO_NOMINAL_RANGE = {
	0xc21b8ee5, 0xb956, 0x4071, { 0x8d, 0xaf, 0x32, 0x5e, 0xdf, 0x5c, 0xab, 0x11 }
};
static const GUID sMF_MT_YUV_MATRIX = {
	0x3e23d450, 0x2c75, 0x4d25, { 0xa0, 0x0e, 0xb9, 0x16, 0x70, 0xd1, 0x23, 0x27 }
};
static const GUID sMF_MT_VIDEO_PRIMARIES = {
	0xdbfbe4d7, 0x0740, 0x4ee0, { 0x81, 0x92, 0x85, 0x0a, 0xb0, 0xe2, 0x19, 0x35 }
};
static const GUID sMF_MT_TRANSFER_FUNCTION = {
	0x5fb0fce9, 0xbe5c, 0x4935, { 0xa8, 0x11, 0xec, 0x83, 0x8f, 0x8e, 0xed, 0x93 }
};
static const GUID sMF_TRANSFORM_ASYNC = {
	0xf81a699a, 0x649a, 0x497d, { 0x8c, 0x73, 0x29, 0xf8, 0xfe, 0xd6, 0xad, 0x7a }
};
static const GUID sMF_TRANSFORM_ASYNC_UNLOCK = {
	0xe5666d6b, 0x3422, 0x4eb6, { 0xa4, 0x21, 0xda, 0x7d, 0xb1, 0xf8, 0xe2, 0x07 }
};
static const GUID sMFT_FRIENDLY_NAME_Attribute = {
	0x314ffbae, 0x5b41, 0x4c95, { 0x9c, 0x19, 0x4e, 0x7d, 0x58, 0x6f, 0xac, 0xe3 }
};
static const GUID sMFSampleExtension_CleanPoint = {
	0x9cdf01d8, 0xa0f0, 0x43ba, { 0xb0, 0x77, 0xea, 0xa0, 0x6c, 0xbd, 0x72, 0x8a }
};
static const GUID sIID_IMFTransform = {
	0xbf94c121, 0x5b05, 0x4e6f, { 0x80, 0x00, 0xba, 0x59, 0x89, 0x61, 0x41, 0x4d }
};
static const GUID sIID_IMFMediaEventGenerator = {
	0x2cd0bd52, 0xbcd5, 0x4b89, { 0xb6, 0x2c, 0xea, 0xdc, 0x0c, 0x03, 0x1e, 0x7d }
};
static const GUID sIID_ICodecAPI = {
	0x901db4c7, 0x31ce, 0x41a2, { 0x85, 0xdc, 0x8f, 0xa0, 0xbf, 0x41, 0xb8, 0xda }
};
/* CODECAPI_AVLowLatencyMode, also MF_LOW_LATENCY */
static const GUID sCODECAPI_AVLowLatencyMode = {
	0x9c27891a, 0xed7a, 0x40e1, { 0x88, 0xe8, 0xb2, 0x27, 0x27, 0xa0, 0x24, 0xee }
};
static const GUID sCODECAPI_AVEncCommonRateControlMode = {
	0x1c0608e9, 0x370c, 0x4710, { 0x8a, 0x58, 0xcb, 0x61, 0x81, 0xc4, 0x24, 0x23 }
};
static const GUID sCODECAPI_AVEncCommonMeanBitRate = {
	0xf7222374, 0x2144, 0x4815, { 0xb5, 0x50, 0xa3, 0x7f, 0x8e, 0x12, 0xee, 0x52 }
};
static const GUID sCODECAPI_AVEncMPVGOPSize = {
	0x95f31b26, 0x95a4, 0x41aa, { 0x93, 0x03, 0x24, 0x6a, 0x7f, 0xc6, 0xee, 0xf1 }
};
static const GUID sCODECAPI_AVEncMPVDefaultBPictureCount = {
	0x8d390aac, 0xdc5c, 0x4200, { 0xb5, 0x7f, 0x81, 0x4d, 0x04, 0xba, 0xba, 0xb2 }
};
static const GUID sCODECAPI_AVEncCommonQuality = {
	0xfcbf57a3, 0x7ea5, 0x4b0c, { 0x96, 0x44, 0x69, 0xb4, 0x0c, 0x39, 0xc3, 0x91 }
};
static const GUID sCODECAPI_AVEncVideoEncodeQP = {
	0x2cb5696b, 0x23fb, 0x4ce1, { 0xa0, 0xf9, 0xef, 0x5b, 0x90, 0xfd, 0x55, 0xca }
};
static const GUID sCODECAPI_AVEncVideoForceKeyFrame = {
	0x398c1b98, 0x8353, 0x475a, { 0x9e, 0xf2, 0x8f, 0x26, 0x5d, 0x26, 0x03, 0x45 }
};

/* values from codecapi.h and mfobjects.h */
#define HEVC_MF_RC_QUALITY 3       /* eAVEncCommonRateControlMode_Quality */
#define HEVC_MF_RC_LOW_DELAY_VBR 4 /* eAVEncCommonRateControlMode_LowDelayVBR */
#define HEVC_MF_PROFILE_MAIN 1     /* eAVEncH265VProfile_Main_420_8 */
#define HEVC_MF_PROFILE_MAIN444 6  /* eAVEncH265VProfile_Main_444_8 */
#define H264_MF_PROFILE_HIGH 100   /* eAVEncH264VProfile_High, as FFmpeg's h264_vaapi makes */
#define HEVC_MF_INTERLACE_PROGRESSIVE 2
#define HEVC_MF_RANGE_0_255 1         /* MFNominalRange_0_255 */
#define HEVC_MF_MATRIX_BT709 1        /* MFVideoTransferMatrix_BT709 */
#define HEVC_MF_PRIMARIES_BT709 2     /* MFVideoPrimaries_BT709 */
#define HEVC_MF_TRANSFER_709 5        /* MFVideoTransFunc_709 */
#define HEVC_MF_GOP 100000            /* IDR pictures when asked for, not by count */
#define HEVC_MF_TIMEOUT_MS 1000       /* the most a frame may take */
#define HEVC_MF_FIRST_TIMEOUT_MS 3000 /* the first: the GPU's session starts */
#define HEVC_MF_FRAME_RATE 30         /* nominal: the samples carry the real durations */
#define HEVC_MF_DEVICES 16

/* HEVC NAL unit types */
#define HEVC_NAL_IRAP_FIRST 16 /* BLA_W_LP */
#define HEVC_NAL_IRAP_LAST 21  /* CRA_NUT */
#define HEVC_NAL_VPS 32
#define HEVC_NAL_SPS 33
#define HEVC_NAL_PPS 34

/* H.264 NAL unit types */
#define H264_NAL_IDR 5
#define H264_NAL_SPS 7
#define H264_NAL_PPS 8

typedef HRESULT(__stdcall* pfnMFStartup)(ULONG Version, DWORD dwFlags);
typedef HRESULT(__stdcall* pfnMFShutdown)(void);
typedef HRESULT(__stdcall* pfnMFCreateSample)(IMFSample** ppIMFSample);
typedef HRESULT(__stdcall* pfnMFCreateMemoryBuffer)(DWORD cbMaxLength, IMFMediaBuffer** ppBuffer);
typedef HRESULT(__stdcall* pfnMFCreateMediaType)(IMFMediaType** ppMFType);
typedef HRESULT(__stdcall* pfnMFTEnumEx)(GUID guidCategory, UINT32 Flags,
                                         const MFT_REGISTER_TYPE_INFO* pInputType,
                                         const MFT_REGISTER_TYPE_INFO* pOutputType,
                                         IMFActivate*** pppMFTActivate, UINT32* pnumMFTActivate);
typedef HRESULT(__stdcall* pfnMFTEnum2)(GUID guidCategory, UINT32 Flags,
                                        const MFT_REGISTER_TYPE_INFO* pInputType,
                                        const MFT_REGISTER_TYPE_INFO* pOutputType,
                                        IMFAttributes* pAttributes, IMFActivate*** pppMFTActivate,
                                        UINT32* pnumMFTActivate);
typedef HRESULT(__stdcall* pfnMFCreateAttributes)(IMFAttributes** ppMFAttributes,
                                                  UINT32 cInitialSize);
typedef HRESULT(__stdcall* pfnCoIncrementMTAUsage)(void** pCookie);

struct S_HEVC_MF_ENC
{
	wLog* log;
	HEVC_MF_ENC_CODEC codec;
	char name[256];
	UINT32 width;
	UINT32 height;
	BOOL i444; /* HEVC Main 4:4:4 from AYUV, else 4:2:0 from NV12 */

	HMODULE mfplat;
	BOOL started;
	pfnMFStartup MFStartup;
	pfnMFShutdown MFShutdown;
	pfnMFCreateSample MFCreateSample;
	pfnMFCreateMemoryBuffer MFCreateMemoryBuffer;
	pfnMFCreateMediaType MFCreateMediaType;
	pfnMFTEnumEx MFTEnumEx;
	pfnMFTEnum2 MFTEnum2;                     /* Windows 10 1703 on, else nullptr */
	pfnMFCreateAttributes MFCreateAttributes; /* with MFTEnum2 */
	char offAdapter[512]; /* set when the encoders came in merit order, not the GPUs': why */
	/* the GPUs the encoders were listed for (enum_encoders), and each encoder's GPU (gpuOf, an
	 * index of gpus; SIZE_MAX in merit order) */
	FREERDP_DXGI_ADAPTER gpus[FREERDP_DXGI_ADAPTERS_MAX];
	size_t gpuOf[HEVC_MF_DEVICES];

	IMFActivate* activate;
	IMFTransform* mft;
	IMFMediaEventGenerator* events;
	ICodecAPI* codecApi;
	BOOL providesSamples;
	DWORD outputSize;
	BOOL streaming;
	LONGLONG time; /* the next sample's time, 100 ns */
	UINT64 frames; /* encoded */

	/* The encoder gives a frame its bits from the nominal frame rate, not from the sample's
	 * duration: the mean bit rate it is told is scaled by the real frame rate, so a frame gets
	 * the target bit rate x its duration (frames come on damage, at any rate). */
	UINT32 kbps;        /* the target */
	UINT32 meanBitRate; /* what the encoder was told, bit/s */
	double frameMs;     /* the mean frame duration, moving */
	BOOL rateFollows;   /* FALSE once the encoder refused a new mean bit rate */

	UINT32 needInput;  /* METransformNeedInput not yet answered */
	UINT32 haveOutput; /* METransformHaveOutput not yet collected */

	BYTE* seqHdr; /* the parameter sets (Annex B), from the output type */
	UINT32 seqHdrSize;
	BYTE* out;
	size_t outSize;
	size_t outCapacity;
};

#define RELEASE(x)                   \
	do                               \
	{                                \
		if (x)                       \
			(x)->lpVtbl->Release(x); \
		(x) = nullptr;               \
	} while (0)

/* the devices, found once a process */
static INIT_ONCE devicesOnce[2] = { INIT_ONCE_STATIC_INIT, INIT_ONCE_STATIC_INIT };
static char deviceNames[2][HEVC_MF_DEVICES][256];
static size_t deviceCount[2] = WINPR_C_ARRAY_INIT;
static char unavailable[2][256];

static const char* codec_name(HEVC_MF_ENC_CODEC codec)
{
	return (codec == HEVC_MF_ENC_H264) ? "H.264" : "HEVC";
}

/* the index of the codec's devices */
static size_t codec_index(HEVC_MF_ENC_CODEC codec)
{
	return (codec == HEVC_MF_ENC_H264) ? 1 : 0;
}

void hevc_mf_enc_free(HEVC_MF_ENC* enc)
{
	if (!enc)
		return;
	if (enc->mft && enc->streaming)
	{
		(void)IMFTransform_ProcessMessage(enc->mft, MFT_MESSAGE_NOTIFY_END_OF_STREAM, 0);
		(void)IMFTransform_ProcessMessage(enc->mft, MFT_MESSAGE_NOTIFY_END_STREAMING, 0);
	}
	RELEASE(enc->codecApi);
	RELEASE(enc->events);
	RELEASE(enc->mft);
	if (enc->activate)
	{
		(void)IMFActivate_ShutdownObject(enc->activate);
		RELEASE(enc->activate);
	}
	if (enc->started && enc->MFShutdown)
		(void)enc->MFShutdown();
	if (enc->mfplat)
		FreeLibrary(enc->mfplat);
	if (enc->seqHdr)
		CoTaskMemFree(enc->seqHdr);
	free(enc->out);
	free(enc);
}

const char* hevc_mf_enc_name(const HEVC_MF_ENC* enc)
{
	return enc ? enc->name : "";
}

static BOOL load(HEVC_MF_ENC* enc)
{
	/* Windows' own mfplat.dll only, never one beside the program (the DLL search order) */
	enc->mfplat = LoadLibraryExA("mfplat.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (!enc->mfplat)
		return FALSE;
	enc->MFStartup = GetProcAddressAs(enc->mfplat, "MFStartup", pfnMFStartup);
	enc->MFShutdown = GetProcAddressAs(enc->mfplat, "MFShutdown", pfnMFShutdown);
	enc->MFCreateSample = GetProcAddressAs(enc->mfplat, "MFCreateSample", pfnMFCreateSample);
	enc->MFCreateMemoryBuffer =
	    GetProcAddressAs(enc->mfplat, "MFCreateMemoryBuffer", pfnMFCreateMemoryBuffer);
	enc->MFCreateMediaType =
	    GetProcAddressAs(enc->mfplat, "MFCreateMediaType", pfnMFCreateMediaType);
	enc->MFTEnumEx = GetProcAddressAs(enc->mfplat, "MFTEnumEx", pfnMFTEnumEx);
	enc->MFTEnum2 = GetProcAddressAs(enc->mfplat, "MFTEnum2", pfnMFTEnum2);
	enc->MFCreateAttributes =
	    GetProcAddressAs(enc->mfplat, "MFCreateAttributes", pfnMFCreateAttributes);
	if (!enc->MFStartup || !enc->MFShutdown || !enc->MFCreateSample || !enc->MFCreateMemoryBuffer ||
	    !enc->MFCreateMediaType || !enc->MFTEnumEx)
		return FALSE;
	if (FAILED(enc->MFStartup(MF_VERSION, MFSTARTUP_NOSOCKET)))
		return FALSE;
	enc->started = TRUE;
	return TRUE;
}

static void unload(HEVC_MF_ENC* enc)
{
	if (enc->started)
		(void)enc->MFShutdown();
	enc->started = FALSE;
	if (enc->mfplat)
		FreeLibrary(enc->mfplat);
	enc->mfplat = nullptr;
}

/* the friendly name of an encoder MFT, UTF-8 */
static void encoder_name(HEVC_MF_ENC_CODEC codec, IMFActivate* act, char* buf, size_t size)
{
	WCHAR* name = nullptr;
	UINT32 len = 0;
	buf[0] = '\0';
	if (SUCCEEDED(IMFActivate_GetAllocatedString(act, &sMFT_FRIENDLY_NAME_Attribute, &name, &len)))
	{
		if (WideCharToMultiByte(CP_UTF8, 0, name, -1, buf, (int)size, nullptr, nullptr) <= 0)
			buf[0] = '\0';
		CoTaskMemFree(name);
	}
	if (!buf[0])
		(void)_snprintf(buf, size, "hardware %s encoder MFT", codec_name(codec));
}

/* the hardware encoders of every GPU, the high-performance one first (MFTEnum2 with each GPU's
 * LUID; docs/codec-system.md rule 2: every GPU is tried), each GPU's in its merit order, at most
 * HEVC_MF_DEVICES. When this Windows cannot say (no MFTEnum2) or no GPU lists one: all of them
 * in merit order, and enc->offAdapter says why. */
static HRESULT enum_encoders(HEVC_MF_ENC* enc, IMFActivate*** acts, UINT32* count)
{
	MFT_REGISTER_TYPE_INFO outInfo = { sMFMediaType_Video, (enc->codec == HEVC_MF_ENC_H264)
		                                                       ? sMFVideoFormat_H264
		                                                       : sMFVideoFormat_HEVC };
	const UINT32 flags = MFT_ENUM_FLAG_HARDWARE | MFT_ENUM_FLAG_SORTANDFILTER;
	const size_t gpus = freerdp_dxgi_adapters(enc->gpus, ARRAYSIZE(enc->gpus));
	*acts = nullptr;
	*count = 0;
	for (size_t x = 0; x < ARRAYSIZE(enc->gpuOf); x++)
		enc->gpuOf[x] = SIZE_MAX;
	enc->offAdapter[0] = '\0';
	if (gpus == 0)
		(void)_snprintf(enc->offAdapter, sizeof(enc->offAdapter),
		                "merit order: no hardware graphics adapter found");
	else if (!enc->MFTEnum2 || !enc->MFCreateAttributes)
		(void)_snprintf(enc->offAdapter, sizeof(enc->offAdapter),
		                "merit order: this Windows has no MFTEnum2 to ask each GPU");
	else
	{
		IMFActivate** all = (IMFActivate**)CoTaskMemAlloc(sizeof(IMFActivate*) * HEVC_MF_DEVICES);
		UINT32 n = 0;
		HRESULT failed = S_OK;
		for (size_t g = 0; all && (g < gpus); g++)
		{
			const LUID luid = { .LowPart = enc->gpus[g].luidLow,
				                .HighPart = enc->gpus[g].luidHigh };
			IMFAttributes* attrs = nullptr;
			IMFActivate** one = nullptr;
			UINT32 k = 0;
			HRESULT hr = enc->MFCreateAttributes(&attrs, 1);
			if (SUCCEEDED(hr))
				hr = IMFAttributes_SetBlob(attrs, &sMFT_ENUM_ADAPTER_LUID, (const UINT8*)&luid,
				                           sizeof(luid));
			if (SUCCEEDED(hr))
				hr = enc->MFTEnum2(sMFT_CATEGORY_VIDEO_ENCODER, flags, nullptr, &outInfo, attrs,
				                   &one, &k);
			RELEASE(attrs);
			if (FAILED(hr))
			{
				failed = hr;
				continue;
			}
			for (UINT32 i = 0; i < k; i++)
			{
				if (n < HEVC_MF_DEVICES)
				{
					enc->gpuOf[n] = g;
					all[n++] = one[i];
				}
				else
					IMFActivate_Release(one[i]);
			}
			CoTaskMemFree(one);
		}
		if (all && (n > 0))
		{
			*acts = all;
			*count = n;
			return S_OK;
		}
		CoTaskMemFree(all);
		if (FAILED(failed))
			(void)_snprintf(enc->offAdapter, sizeof(enc->offAdapter),
			                "merit order: MFTEnum2 failed: 0x%08" PRIX32, (UINT32)failed);
		else
			(void)_snprintf(enc->offAdapter, sizeof(enc->offAdapter),
			                "merit order: no GPU lists a hardware %s encoder",
			                codec_name(enc->codec));
	}
	return enc->MFTEnumEx(sMFT_CATEGORY_VIDEO_ENCODER, flags, nullptr, &outInfo, acts, count);
}

/* "<encoder MFT> (<GPU>)", or the MFT alone in merit order */
static void encoder_label(HEVC_MF_ENC* enc, IMFActivate* act, size_t i, char* buf, size_t size)
{
	char mft[160] = WINPR_C_ARRAY_INIT;
	encoder_name(enc->codec, act, mft, sizeof(mft));
	if ((i < ARRAYSIZE(enc->gpuOf)) && (enc->gpuOf[i] < ARRAYSIZE(enc->gpus)))
		(void)_snprintf(buf, size, "%s (%s)", mft, enc->gpus[enc->gpuOf[i]].name);
	else
		(void)_snprintf(buf, size, "%s", mft);
}

static BOOL CALLBACK find_devices(PINIT_ONCE once, PVOID param, PVOID* context)
{
	WINPR_UNUSED(once);
	WINPR_UNUSED(context);
	const HEVC_MF_ENC_CODEC codec = (HEVC_MF_ENC_CODEC)(size_t)param;
	const size_t c = codec_index(codec);

	/* The MFT is a COM object: a thread that never joined an apartment (the encoder's) may use
	 * it only while the process has a multithreaded apartment, which this keeps for good. A
	 * thread of its own apartment is not changed. */
	HMODULE ole = LoadLibraryExA("ole32.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
	if (ole)
	{
		pfnCoIncrementMTAUsage inc =
		    GetProcAddressAs(ole, "CoIncrementMTAUsage", pfnCoIncrementMTAUsage);
		void* cookie = nullptr;
		if (!inc || FAILED(inc(&cookie)))
			FreeLibrary(ole); /* kept loaded while the apartment lives */
	}

	HEVC_MF_ENC probe = WINPR_C_ARRAY_INIT;
	probe.codec = codec;
	if (!load(&probe))
	{
		(void)_snprintf(unavailable[c], sizeof(unavailable[c]),
		                "no Media Foundation (mfplat.dll): a Windows N edition needs the Media "
		                "Feature Pack");
		unload(&probe);
		return TRUE;
	}
	IMFActivate** acts = nullptr;
	UINT32 count = 0;
	const HRESULT hr = enum_encoders(&probe, &acts, &count);
	if (SUCCEEDED(hr))
	{
		for (UINT32 i = 0; i < count; i++)
		{
			if (deviceCount[c] < HEVC_MF_DEVICES)
			{
				encoder_label(&probe, acts[i], i, deviceNames[c][deviceCount[c]], 256);
				deviceCount[c]++;
			}
			IMFActivate_Release(acts[i]);
		}
		CoTaskMemFree(acts);
	}
	unload(&probe);
	if (FAILED(hr))
		(void)_snprintf(unavailable[c], sizeof(unavailable[c]),
		                "MFTEnumEx for hardware %s encoders failed: 0x%08" PRIX32,
		                codec_name(codec), (UINT32)hr);
	else if (deviceCount[c] == 0)
		(void)_snprintf(unavailable[c], sizeof(unavailable[c]),
		                "no hardware %s encoder MFT: the GPU's driver offers none",
		                codec_name(codec));
	return TRUE;
}

static void devices(HEVC_MF_ENC_CODEC codec)
{
	(void)InitOnceExecuteOnce(&devicesOnce[codec_index(codec)], find_devices, (PVOID)(size_t)codec,
	                          nullptr);
}

size_t hevc_mf_enc_list(HEVC_MF_ENC_CODEC codec, char names[][256], size_t max)
{
	devices(codec);
	const size_t c = codec_index(codec);
	const size_t n = MIN(max, deviceCount[c]);
	for (size_t x = 0; x < n; x++)
		(void)_snprintf(names[x], 256, "%s", deviceNames[c][x]);
	return n;
}

const char* hevc_mf_enc_unavailable(HEVC_MF_ENC_CODEC codec)
{
	devices(codec);
	return unavailable[codec_index(codec)];
}

/* the device @p device (an id of hevc_mf_enc_list(), < 0: the first) */
static BOOL find_encoder(HEVC_MF_ENC* enc, INT32 device)
{
	IMFActivate** acts = nullptr;
	UINT32 count = 0;
	const HRESULT hr = enum_encoders(enc, &acts, &count);
	if (FAILED(hr) || (count == 0))
	{
		WLog_Print(enc->log, WLOG_DEBUG,
		           "Media Foundation: no hardware %s encoder (0x%08" PRIX32 ")",
		           codec_name(enc->codec), (UINT32)hr);
		CoTaskMemFree(acts);
		return FALSE;
	}
	const UINT32 pick = (device < 0) ? 0 : (UINT32)device;
	for (UINT32 i = 0; i < count; i++)
	{
		if (i == pick)
			enc->activate = acts[i];
		else
			IMFActivate_Release(acts[i]);
	}
	CoTaskMemFree(acts);
	if (!enc->activate)
	{
		WLog_Print(enc->log, WLOG_DEBUG, "Media Foundation: no hardware %s encoder %" PRId32,
		           codec_name(enc->codec), device);
		return FALSE;
	}
	encoder_label(enc, enc->activate, pick, enc->name, sizeof(enc->name));
	if (enc->offAdapter[0])
	{
		/* Windows' _snprintf leaves no terminator when it cuts: the last byte is kept for it */
		char full[sizeof(enc->name)] = WINPR_C_ARRAY_INIT;
		(void)_snprintf(full, sizeof(full) - 1, "%s (%s)", enc->name, enc->offAdapter);
		memcpy(enc->name, full, sizeof(full));
	}
	return TRUE;
}

static HRESULT set_value(HEVC_MF_ENC* enc, const GUID* key, VARTYPE vt, UINT64 value,
                         const char* what)
{
	if (!enc->codecApi)
		return E_NOINTERFACE;
	VARIANT var;
	VariantInit(&var);
	V_VT(&var) = vt;
	if (vt == VT_UI8)
		V_UI8(&var) = value;
	else
		V_UI4(&var) = (ULONG)value;
	const HRESULT hr = ICodecAPI_SetValue(enc->codecApi, key, &var);
	if (FAILED(hr))
		WLog_Print(enc->log, WLOG_DEBUG, "%s: %s %" PRIu64 ": 0x%08" PRIX32, enc->name, what, value,
		           (UINT32)hr);
	return hr;
}

static HRESULT set_ui4(HEVC_MF_ENC* enc, const GUID* key, UINT32 value, const char* what)
{
	return set_value(enc, key, VT_UI4, value, what);
}

/* the rate control, before the media types: the NVIDIA encoder MFTs take the settings only
 * then (av1_mf.c: set after them they return S_OK and are ignored) */
static void configure_rate(HEVC_MF_ENC* enc, HEVC_MF_ENC_RATE rate, UINT32 qp)
{
	if (rate == HEVC_MF_ENC_VBR)
	{
		(void)set_ui4(enc, &sCODECAPI_AVEncCommonRateControlMode, HEVC_MF_RC_LOW_DELAY_VBR,
		              "AVEncCommonRateControlMode");
		(void)set_ui4(enc, &sCODECAPI_AVEncCommonMeanBitRate, enc->meanBitRate,
		              "AVEncCommonMeanBitRate");
		return;
	}
	(void)set_ui4(enc, &sCODECAPI_AVEncCommonRateControlMode, HEVC_MF_RC_QUALITY,
	              "AVEncCommonRateControlMode");
	/* the QP in the low 16 bits (as h264_mf.c); an encoder without it gets the 0..100 quality
	 * scale (lower QP is better) */
	if (FAILED(set_value(enc, &sCODECAPI_AVEncVideoEncodeQP, VT_UI8, qp & 0xFFFF,
	                     "AVEncVideoEncodeQP")))
		(void)set_ui4(enc, &sCODECAPI_AVEncCommonQuality, 100u - (MIN(qp, 51u) * 100u / 51u),
		              "AVEncCommonQuality");
}

/* what libfreerdp/primitives makes: BT.709, full range, as the other encoders' VUI says */
static void set_colour(IMFMediaType* type)
{
	(void)IMFMediaType_SetUINT32(type, &sMF_MT_VIDEO_NOMINAL_RANGE, HEVC_MF_RANGE_0_255);
	(void)IMFMediaType_SetUINT32(type, &sMF_MT_YUV_MATRIX, HEVC_MF_MATRIX_BT709);
	(void)IMFMediaType_SetUINT32(type, &sMF_MT_VIDEO_PRIMARIES, HEVC_MF_PRIMARIES_BT709);
	(void)IMFMediaType_SetUINT32(type, &sMF_MT_TRANSFER_FUNCTION, HEVC_MF_TRANSFER_709);
}

static BOOL set_input_type(HEVC_MF_ENC* enc, UINT64 size, UINT64 frameRate)
{
	for (int colour = 1; colour >= 0; colour--)
	{
		IMFMediaType* type = nullptr;
		const GUID* wanted = enc->i444 ? &sMFVideoFormat_AYUV : &sMFVideoFormat_NV12;
		const char* wantedName = enc->i444 ? "AYUV" : "NV12";
		BOOL found = FALSE;
		for (DWORD i = 0; !found; i++)
		{
			if (FAILED(IMFTransform_GetInputAvailableType(enc->mft, 0, i, &type)))
				break;
			GUID sub = WINPR_C_ARRAY_INIT;
			found = SUCCEEDED(IMFMediaType_GetGUID(type, &sMF_MT_SUBTYPE, &sub)) &&
			        IsEqualGUID(&sub, wanted);
			if (!found)
				RELEASE(type);
		}
		if (!found)
		{
			/* 4:4:4: the MFT has no full colour input, so it can't make Main 4:4:4 */
			WLog_Print(enc->log, enc->i444 ? WLOG_DEBUG : WLOG_WARN, "%s takes no %s", enc->name,
			           wantedName);
			return FALSE;
		}
		(void)IMFMediaType_SetUINT64(type, &sMF_MT_FRAME_SIZE, size);
		(void)IMFMediaType_SetUINT64(type, &sMF_MT_FRAME_RATE, frameRate);
		(void)IMFMediaType_SetUINT32(type, &sMF_MT_DEFAULT_STRIDE,
		                             enc->i444 ? enc->width * 4 : enc->width);
		(void)IMFMediaType_SetUINT32(type, &sMF_MT_INTERLACE_MODE, HEVC_MF_INTERLACE_PROGRESSIVE);
		/* an encoder that refuses the colours gets the type without */
		if (colour)
			set_colour(type);
		const HRESULT hr = IMFTransform_SetInputType(enc->mft, 0, type, 0);
		RELEASE(type);
		if (SUCCEEDED(hr))
			return TRUE;
		WLog_Print(enc->log, colour ? WLOG_DEBUG : WLOG_WARN, "%s: SetInputType %s%s: 0x%08" PRIX32,
		           enc->name, wantedName, colour ? " BT.709 full range" : "", (UINT32)hr);
	}
	return FALSE;
}

static BOOL configure(HEVC_MF_ENC* enc, HEVC_MF_ENC_RATE rate, UINT32 qp)
{
	HRESULT hr = IMFActivate_ActivateObject(enc->activate, &sIID_IMFTransform, (void**)&enc->mft);
	if (FAILED(hr))
	{
		WLog_Print(enc->log, WLOG_WARN, "%s: ActivateObject 0x%08" PRIX32, enc->name, (UINT32)hr);
		return FALSE;
	}

	IMFAttributes* attr = nullptr;
	UINT32 async = 0;
	if (SUCCEEDED(IMFTransform_GetAttributes(enc->mft, &attr)) && attr)
	{
		(void)IMFAttributes_GetUINT32(attr, &sMF_TRANSFORM_ASYNC, &async);
		(void)IMFAttributes_SetUINT32(attr, &sMF_TRANSFORM_ASYNC_UNLOCK, TRUE);
		(void)IMFAttributes_SetUINT32(attr, &sCODECAPI_AVLowLatencyMode, TRUE);
		RELEASE(attr);
	}
	/* hardware encoders are asynchronous: they say when they need input and have output */
	if (!async || FAILED(IMFTransform_QueryInterface(enc->mft, &sIID_IMFMediaEventGenerator,
	                                                 (void**)&enc->events)))
	{
		WLog_Print(enc->log, WLOG_WARN, "%s is no asynchronous encoder", enc->name);
		return FALSE;
	}

	if (SUCCEEDED(IMFTransform_QueryInterface(enc->mft, &sIID_ICodecAPI, (void**)&enc->codecApi)))
	{
		(void)set_ui4(enc, &sCODECAPI_AVLowLatencyMode, 1, "AVLowLatencyMode");
		configure_rate(enc, rate, qp);
		(void)set_ui4(enc, &sCODECAPI_AVEncMPVGOPSize, HEVC_MF_GOP, "AVEncMPVGOPSize");
		/* every picture refers to the one before it, nothing held back */
		(void)set_ui4(enc, &sCODECAPI_AVEncMPVDefaultBPictureCount, 0,
		              "AVEncMPVDefaultBPictureCount");
	}

	/* the output type first, then the input. The colours on both: an encoder writes its VUI from
	 * either (AMD's MFT said limited range over full range data with them on the input only) */
	const UINT64 size = ((UINT64)enc->width << 32) | enc->height;
	const UINT64 frameRate = ((UINT64)HEVC_MF_FRAME_RATE << 32) | 1;
	for (int colour = 1; colour >= 0; colour--)
	{
		IMFMediaType* type = nullptr;
		if (FAILED(enc->MFCreateMediaType(&type)))
			return FALSE;
		(void)IMFMediaType_SetGUID(type, &sMF_MT_MAJOR_TYPE, &sMFMediaType_Video);
		const BOOL h264 = (enc->codec == HEVC_MF_ENC_H264);
		(void)IMFMediaType_SetGUID(type, &sMF_MT_SUBTYPE,
		                           h264 ? &sMFVideoFormat_H264 : &sMFVideoFormat_HEVC);
		(void)IMFMediaType_SetUINT32(type, &sMF_MT_MPEG2_PROFILE,
		                             h264        ? H264_MF_PROFILE_HIGH
		                             : enc->i444 ? HEVC_MF_PROFILE_MAIN444
		                                         : HEVC_MF_PROFILE_MAIN);
		if (enc->meanBitRate > 0)
			(void)IMFMediaType_SetUINT32(type, &sMF_MT_AVG_BITRATE, enc->meanBitRate);
		(void)IMFMediaType_SetUINT64(type, &sMF_MT_FRAME_SIZE, size);
		(void)IMFMediaType_SetUINT64(type, &sMF_MT_FRAME_RATE, frameRate);
		(void)IMFMediaType_SetUINT64(type, &sMF_MT_PIXEL_ASPECT_RATIO, ((UINT64)1 << 32) | 1);
		(void)IMFMediaType_SetUINT32(type, &sMF_MT_INTERLACE_MODE, HEVC_MF_INTERLACE_PROGRESSIVE);
		if (colour)
			set_colour(type);
		hr = IMFTransform_SetOutputType(enc->mft, 0, type, 0);
		RELEASE(type);
		if (SUCCEEDED(hr))
			break;
		if (colour)
			WLog_Print(enc->log, WLOG_DEBUG, "%s: SetOutputType %s BT.709 full range: 0x%08" PRIX32,
			           enc->name, codec_name(enc->codec), (UINT32)hr);
	}
	if (FAILED(hr))
	{
		WLog_Print(enc->log, WLOG_WARN, "%s refuses %s %s %" PRIu32 "x%" PRIu32 ": 0x%08" PRIX32,
		           enc->name, codec_name(enc->codec),
		           (enc->codec == HEVC_MF_ENC_H264) ? "High"
		           : enc->i444                      ? "Main 4:4:4"
		                                            : "Main",
		           enc->width, enc->height, (UINT32)hr);
		return FALSE;
	}
	if (!set_input_type(enc, size, frameRate))
		return FALSE;

	MFT_OUTPUT_STREAM_INFO info = WINPR_C_ARRAY_INIT;
	if (FAILED(IMFTransform_GetOutputStreamInfo(enc->mft, 0, &info)))
		return FALSE;
	enc->providesSamples = (info.dwFlags & (MFT_OUTPUT_STREAM_PROVIDES_SAMPLES |
	                                        MFT_OUTPUT_STREAM_CAN_PROVIDE_SAMPLES)) != 0;
	/* the most a picture may take when the encoder doesn't say: its raw size */
	const DWORD raw =
	    enc->i444 ? (enc->width * enc->height * 3) : (enc->width * enc->height * 3 / 2);
	enc->outputSize = info.cbSize ? info.cbSize : raw;

	if (FAILED(IMFTransform_ProcessMessage(enc->mft, MFT_MESSAGE_NOTIFY_BEGIN_STREAMING, 0)) ||
	    FAILED(IMFTransform_ProcessMessage(enc->mft, MFT_MESSAGE_NOTIFY_START_OF_STREAM, 0)))
		return FALSE;
	enc->streaming = TRUE;
	return TRUE;
}

HEVC_MF_ENC* hevc_mf_enc_new(wLog* log, HEVC_MF_ENC_CODEC codec, BOOL i444, UINT32 width,
                             UINT32 height, HEVC_MF_ENC_RATE rate, UINT32 kbps, UINT32 qp,
                             INT32 device)
{
	/* NV12 has a chroma sample for every 2x2 block; HEVC 4:4:4 alone takes full colour */
	if ((i444 && (codec != HEVC_MF_ENC_HEVC)) || (width == 0) || (height == 0) || (width % 2) ||
	    (height % 2) || (width > 16384) || (height > 16384) ||
	    ((rate == HEVC_MF_ENC_VBR) && (kbps == 0)) ||
	    ((rate == HEVC_MF_ENC_CQP) && ((qp == 0) || (qp > 51))))
		return nullptr;
	devices(codec);
	HEVC_MF_ENC* enc = calloc(1, sizeof(HEVC_MF_ENC));
	if (!enc)
		return nullptr;
	enc->log = log;
	enc->codec = codec;
	enc->i444 = i444;
	enc->width = width;
	enc->height = height;
	enc->kbps = (rate == HEVC_MF_ENC_VBR) ? kbps : 0;
	enc->meanBitRate = enc->kbps * 1000u;
	enc->frameMs = 1000.0 / HEVC_MF_FRAME_RATE;
	enc->rateFollows = (rate == HEVC_MF_ENC_VBR);
	if (!load(enc) || !find_encoder(enc, device) || !configure(enc, rate, qp))
	{
		hevc_mf_enc_free(enc);
		return nullptr;
	}
	return enc;
}

/* wait for the next event of the encoder: counts NeedInput and HaveOutput */
static BOOL next_event(HEVC_MF_ENC* enc, UINT64 deadline)
{
	for (;;)
	{
		IMFMediaEvent* ev = nullptr;
		const HRESULT hr = IMFMediaEventGenerator_GetEvent(enc->events, MF_EVENT_FLAG_NO_WAIT, &ev);
		if (hr == MF_E_NO_EVENTS_AVAILABLE)
		{
			if (GetTickCount64() > deadline)
			{
				WLog_Print(enc->log, WLOG_WARN, "%s: no answer in time", enc->name);
				return FALSE;
			}
			Sleep(1);
			continue;
		}
		if (FAILED(hr))
		{
			WLog_Print(enc->log, WLOG_WARN, "%s: GetEvent 0x%08" PRIX32, enc->name, (UINT32)hr);
			return FALSE;
		}
		MediaEventType type = MEUnknown;
		HRESULT status = S_OK;
		(void)IMFMediaEvent_GetType(ev, &type);
		(void)IMFMediaEvent_GetStatus(ev, &status);
		RELEASE(ev);
		if (FAILED(status))
		{
			WLog_Print(enc->log, WLOG_WARN, "%s: event %" PRIu32 " failed: 0x%08" PRIX32, enc->name,
			           (UINT32)type, (UINT32)status);
			return FALSE;
		}
		if (type == METransformNeedInput)
			enc->needInput++;
		else if (type == METransformHaveOutput)
			enc->haveOutput++;
		return TRUE;
	}
}

static BOOL feed(HEVC_MF_ENC* enc, const BYTE* const planes[3], const UINT32 strides[3],
                 UINT32 durationMs)
{
	const UINT32 w = enc->width;
	const UINT32 h = enc->height;
	const DWORD size = enc->i444 ? (w * h * 4) : (w * h * 3 / 2);
	IMFMediaBuffer* buf = nullptr;
	IMFSample* sample = nullptr;
	BYTE* p = nullptr;
	BOOL rc = FALSE;

	if (FAILED(enc->MFCreateMemoryBuffer(size, &buf)) ||
	    FAILED(IMFMediaBuffer_Lock(buf, &p, nullptr, nullptr)))
		goto fail;
	if (enc->i444)
	{
		/* full resolution planes into AYUV: V U Y A bytes */
		for (UINT32 y = 0; y < h; y++)
		{
			const BYTE* py = &planes[0][1ull * y * strides[0]];
			const BYTE* pu = &planes[1][1ull * y * strides[1]];
			const BYTE* pv = &planes[2][1ull * y * strides[2]];
			BYTE* d = &p[4ull * y * w];
			for (UINT32 x = 0; x < w; x++)
			{
				d[4 * x] = pv[x];
				d[4 * x + 1] = pu[x];
				d[4 * x + 2] = py[x];
				d[4 * x + 3] = 0xFF;
			}
		}
		goto filled;
	}
	for (UINT32 y = 0; y < h; y++)
		memcpy(&p[1ull * y * w], &planes[0][1ull * y * strides[0]], w);
	BYTE* uv = &p[1ull * w * h];
	for (UINT32 y = 0; y < h / 2; y++)
	{
		const BYTE* u = &planes[1][1ull * y * strides[1]];
		const BYTE* v = &planes[2][1ull * y * strides[2]];
		BYTE* d = &uv[1ull * y * w];
		for (UINT32 x = 0; x < w / 2; x++)
		{
			d[2 * x] = u[x];
			d[2 * x + 1] = v[x];
		}
	}
filled:
	(void)IMFMediaBuffer_Unlock(buf);
	(void)IMFMediaBuffer_SetCurrentLength(buf, size);
	if (FAILED(enc->MFCreateSample(&sample)) || FAILED(IMFSample_AddBuffer(sample, buf)))
		goto fail;
	const LONGLONG duration =
	    (LONGLONG)(durationMs ? durationMs : 1000 / HEVC_MF_FRAME_RATE) * 10000;
	(void)IMFSample_SetSampleTime(sample, enc->time);
	(void)IMFSample_SetSampleDuration(sample, duration);
	enc->time += duration;

	const HRESULT hr = IMFTransform_ProcessInput(enc->mft, 0, sample, 0);
	if (FAILED(hr))
	{
		WLog_Print(enc->log, WLOG_WARN, "%s: ProcessInput 0x%08" PRIX32, enc->name, (UINT32)hr);
		goto fail;
	}
	enc->needInput--;
	rc = TRUE;
fail:
	RELEASE(sample);
	RELEASE(buf);
	return rc;
}

static BOOL out_reserve(HEVC_MF_ENC* enc, size_t size)
{
	if (size <= enc->outCapacity)
		return TRUE;
	BYTE* p = realloc(enc->out, size);
	if (!p)
		return FALSE;
	enc->out = p;
	enc->outCapacity = size;
	return TRUE;
}

/* which NAL unit types the Annex B access unit has: bit n for type n (HEVC 0..63, H.264 0..31) */
static UINT64 nal_types(HEVC_MF_ENC_CODEC codec, const BYTE* data, size_t size)
{
	UINT64 types = 0;
	for (size_t i = 0; i + 3 < size; i++)
	{
		if ((data[i] == 0) && (data[i + 1] == 0) && (data[i + 2] == 1))
		{
			const BYTE h = data[i + 3];
			types |= 1ull << ((codec == HEVC_MF_ENC_H264) ? (h & 0x1f) : ((h >> 1) & 0x3f));
			i += 2;
		}
	}
	return types;
}

static BOOL is_annex_b(const BYTE* data, size_t size)
{
	return ((size >= 3) && (data[0] == 0) && (data[1] == 0) && (data[2] == 1)) ||
	       ((size >= 4) && (data[0] == 0) && (data[1] == 0) && (data[2] == 0) && (data[3] == 1));
}

#define NAL_BIT(t) (1ull << (t))

/* the parameter sets a key picture needs in band: VPS, SPS and PPS; H.264: SPS and PPS */
static UINT64 parameter_sets(HEVC_MF_ENC_CODEC codec)
{
	if (codec == HEVC_MF_ENC_H264)
		return NAL_BIT(H264_NAL_SPS) | NAL_BIT(H264_NAL_PPS);
	return NAL_BIT(HEVC_NAL_VPS) | NAL_BIT(HEVC_NAL_SPS) | NAL_BIT(HEVC_NAL_PPS);
}

static BOOL is_irap(HEVC_MF_ENC_CODEC codec, UINT64 types)
{
	if (codec == HEVC_MF_ENC_H264)
		return (types & NAL_BIT(H264_NAL_IDR)) != 0;
	for (unsigned t = HEVC_NAL_IRAP_FIRST; t <= HEVC_NAL_IRAP_LAST; t++)
	{
		if (types & NAL_BIT(t))
			return TRUE;
	}
	return FALSE;
}

static HRESULT process_output(HEVC_MF_ENC* enc, MFT_OUTPUT_DATA_BUFFER* ob)
{
	if (!enc->providesSamples)
	{
		IMFMediaBuffer* b = nullptr;
		if (FAILED(enc->MFCreateMemoryBuffer(enc->outputSize, &b)))
			return E_OUTOFMEMORY;
		if (FAILED(enc->MFCreateSample(&ob->pSample)) ||
		    FAILED(IMFSample_AddBuffer(ob->pSample, b)))
		{
			RELEASE(b);
			RELEASE(ob->pSample);
			return E_OUTOFMEMORY;
		}
		RELEASE(b);
	}
	DWORD status = 0;
	return IMFTransform_ProcessOutput(enc->mft, 0, 1, ob, &status);
}

/* the encoder changed its output type (it may, once it knows the stream): take its own */
static BOOL stream_change(HEVC_MF_ENC* enc)
{
	IMFMediaType* type = nullptr;
	if (FAILED(IMFTransform_GetOutputAvailableType(enc->mft, 0, 0, &type)))
		return FALSE;
	const HRESULT hr = IMFTransform_SetOutputType(enc->mft, 0, type, 0);
	RELEASE(type);
	if (enc->seqHdr)
		CoTaskMemFree(enc->seqHdr);
	enc->seqHdr = nullptr;
	enc->seqHdrSize = 0;
	MFT_OUTPUT_STREAM_INFO info = WINPR_C_ARRAY_INIT;
	if (SUCCEEDED(IMFTransform_GetOutputStreamInfo(enc->mft, 0, &info)) && info.cbSize)
		enc->outputSize = info.cbSize;
	WLog_Print(enc->log, WLOG_DEBUG, "%s: new output type 0x%08" PRIX32, enc->name, (UINT32)hr);
	return SUCCEEDED(hr);
}

static BOOL collect(HEVC_MF_ENC* enc)
{
	MFT_OUTPUT_DATA_BUFFER ob = WINPR_C_ARRAY_INIT;
	IMFMediaBuffer* buf = nullptr;
	BOOL rc = FALSE;

	HRESULT hr = process_output(enc, &ob);
	if ((hr == MF_E_TRANSFORM_STREAM_CHANGE) && stream_change(enc))
	{
		RELEASE(ob.pSample);
		if (ob.pEvents)
			RELEASE(ob.pEvents);
		ob = (MFT_OUTPUT_DATA_BUFFER)WINPR_C_ARRAY_INIT;
		hr = process_output(enc, &ob);
	}
	enc->haveOutput--;
	if (FAILED(hr))
	{
		WLog_Print(enc->log, WLOG_WARN, "%s: ProcessOutput 0x%08" PRIX32, enc->name, (UINT32)hr);
		goto fail;
	}

	if (!enc->seqHdr)
	{
		IMFMediaType* cur = nullptr;
		if (SUCCEEDED(IMFTransform_GetOutputCurrentType(enc->mft, 0, &cur)))
		{
			(void)IMFMediaType_GetAllocatedBlob(cur, &sMF_MT_MPEG_SEQUENCE_HEADER, &enc->seqHdr,
			                                    &enc->seqHdrSize);
			RELEASE(cur);
		}
		/* only an Annex B header can go in front of the access unit */
		if (enc->seqHdr && !is_annex_b(enc->seqHdr, enc->seqHdrSize))
		{
			WLog_Print(enc->log, WLOG_DEBUG, "%s: the output type's header is no Annex B",
			           enc->name);
			CoTaskMemFree(enc->seqHdr);
			enc->seqHdr = nullptr;
			enc->seqHdrSize = 0;
		}
	}

	BYTE* data = nullptr;
	DWORD len = 0;
	if (FAILED(IMFSample_ConvertToContiguousBuffer(ob.pSample, &buf)) ||
	    FAILED(IMFMediaBuffer_Lock(buf, &data, nullptr, &len)))
		goto fail;

	/* Every IDR picture needs the parameter sets in band: the client starts there. An encoder
	 * that keeps them in its output type only gets them put in front. */
	UINT32 clean = 0;
	(void)IMFSample_GetUINT32(ob.pSample, &sMFSampleExtension_CleanPoint, &clean);
	const UINT64 sets = parameter_sets(enc->codec);
	const UINT64 types = nal_types(enc->codec, data, len);
	const BOOL key = clean || is_irap(enc->codec, types);
	const BOOL insert = key && ((types & sets) != sets) && enc->seqHdr;
	const UINT64 have = types | (insert ? nal_types(enc->codec, enc->seqHdr, enc->seqHdrSize) : 0);
	if ((enc->frames == 0) && (!key || ((have & sets) != sets) || !is_annex_b(data, len)))
	{
		WLog_Print(
		    enc->log, WLOG_WARN,
		    "%s: the first access unit is no IDR picture with %s (NAL types 0x%016" PRIX64 ")",
		    enc->name, (enc->codec == HEVC_MF_ENC_H264) ? "SPS and PPS" : "VPS, SPS and PPS", have);
		(void)IMFMediaBuffer_Unlock(buf);
		goto fail;
	}
	if (!out_reserve(enc, (size_t)len + (insert ? enc->seqHdrSize : 0)))
	{
		(void)IMFMediaBuffer_Unlock(buf);
		goto fail;
	}
	size_t pos = 0;
	if (insert)
	{
		memcpy(enc->out, enc->seqHdr, enc->seqHdrSize);
		pos = enc->seqHdrSize;
	}
	memcpy(&enc->out[pos], data, len);
	enc->outSize = pos + len;
	(void)IMFMediaBuffer_Unlock(buf);
	rc = TRUE;

fail:
	RELEASE(buf);
	RELEASE(ob.pSample);
	if (ob.pEvents)
		RELEASE(ob.pEvents);
	return rc;
}

/* the mean bit rate for the real frame rate: target x nominal rate x mean frame duration */
static void follow_frame_rate(HEVC_MF_ENC* enc, UINT32 durationMs)
{
	if (!enc->rateFollows || (durationMs == 0))
		return;
	enc->frameMs += (durationMs - enc->frameMs) / 8.0; /* about the last 8 frames */
	const double want = enc->kbps * 1000.0 * HEVC_MF_FRAME_RATE * enc->frameMs / 1000.0;
	if ((want < 1000.0) || (want > (double)UINT32_MAX))
		return;
	const double now = enc->meanBitRate;
	if ((want > now * 0.95) && (want < now * 1.05))
		return;
	const HRESULT hr =
	    set_ui4(enc, &sCODECAPI_AVEncCommonMeanBitRate, (UINT32)want, "AVEncCommonMeanBitRate");
	if (SUCCEEDED(hr))
	{
		enc->meanBitRate = (UINT32)want;
		return;
	}
	enc->rateFollows = FALSE;
	WLog_Print(enc->log, WLOG_WARN,
	           "%s takes no new mean bit rate (0x%08" PRIX32 "): at %.0f fps it gets the bit "
	           "rate of %d fps",
	           enc->name, (UINT32)hr, 1000.0 / enc->frameMs, HEVC_MF_FRAME_RATE);
}

INT32 hevc_mf_enc_encode(HEVC_MF_ENC* enc, const BYTE* const planes[3], const UINT32 strides[3],
                         UINT32 durationMs, BOOL key, const BYTE** ppData, UINT32* pSize)
{
	WINPR_ASSERT(enc);
	WINPR_ASSERT(planes);
	WINPR_ASSERT(strides);
	WINPR_ASSERT(ppData);
	WINPR_ASSERT(pSize);
	*ppData = nullptr;
	*pSize = 0;

	const UINT64 deadline =
	    GetTickCount64() + ((enc->frames == 0) ? HEVC_MF_FIRST_TIMEOUT_MS : HEVC_MF_TIMEOUT_MS);
	while (enc->needInput == 0)
	{
		if (!next_event(enc, deadline))
			return -1;
	}
	if (key && (enc->frames > 0))
		(void)set_ui4(enc, &sCODECAPI_AVEncVideoForceKeyFrame, 1, "AVEncVideoForceKeyFrame");
	follow_frame_rate(enc, durationMs);
	if (!feed(enc, planes, strides, durationMs))
		return -2;

	/* low latency: each frame comes out before the next goes in */
	while (enc->haveOutput == 0)
	{
		if (!next_event(enc, deadline))
			return -3;
	}
	if (!collect(enc) || (enc->outSize == 0) || (enc->outSize > UINT32_MAX))
		return -4;
	enc->frames++;
	*ppData = enc->out;
	*pSize = (UINT32)enc->outSize;
	return 1;
}
