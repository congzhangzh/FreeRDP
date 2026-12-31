/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 *
 * Copyright 2014 Marc-Andre Moreau <marcandre.moreau@gmail.com>
 * Copyright 2017 Armin Novak <armin.novak@thincast.com>
 * Copyright 2017 Thincast Technologies GmbH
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

#include <ctype.h>
#include <errno.h>
#include <stdint.h>

#include <winpr/assert.h>
#include <winpr/crt.h>
#include <winpr/ssl.h>
#include <winpr/interlocked.h>
#include <winpr/path.h>
#include <winpr/cmdline.h>
#include <winpr/winsock.h>
#include <winpr/sysinfo.h>

#include <freerdp/log.h>
#include <freerdp/version.h>
#include <freerdp/codec/hevc.h>
#include <freerdp/codec/codec_system.h>

#include <winpr/tools/makecert.h>

#ifndef _WIN32
#include <sys/select.h>
#include <signal.h>
#endif

#include "shadow_abilities.h"
#include "shadow_encode_floor.h"
#include "shadow_screens.h"
#include "shadow.h"
#if defined(WITH_SHADOW_SESMAN_UDP)
#include "shadow_sesman_udp.h"
#include "../../libfreerdp/core/listener_quic.h"
#include "shadow_door.h"
#endif
#include "shadow_cert_files.h"
#include "shadow_cert_pair.h"
#include "shadow_gfx_caps.h"
#include "shadow_stats_ipc.h"
#include "shadow_bind.h"
#include "shadow_udp_holder.h"
#include "shadow_config.h"
#include "shadow_cliprdr.h"
#if defined(WITH_SHADOW_CAMERA)
#include "camera/shadow_camera.h"
#endif

#define TAG SERVER_TAG("shadow")

static const char bind_address[] = "bind-address,";

/* how long a server that stops waits for its clients before its subsystem ends */
#define SHADOW_STOP_CLIENTS_MS 1500

#define fail_at(arg, rc) fail_at_((arg), (rc), __FILE__, __func__, __LINE__)
static int fail_at_(const COMMAND_LINE_ARGUMENT_A* arg, int rc, const char* file, const char* fkt,
                    size_t line)
{
	const DWORD level = WLOG_ERROR;
	wLog* log = WLog_Get(TAG);
	if (WLog_IsLevelActive(log, level))
		WLog_PrintTextMessage(log, level, line, file, fkt,
		                      "Command line parsing failed at '%s' value '%s' [%d]", arg->Name,
		                      arg->Value, rc);
	return rc;
}

WINPR_ATTR_NODISCARD
static int command_line_compare(const void* pa, const void* pb)
{
	const COMMAND_LINE_ARGUMENT_A* a = pa;
	const COMMAND_LINE_ARGUMENT_A* b = pb;

	if (!a && !b)
		return 0;
	if (!a)
		return -1;
	if (!b)
		return 1;

	return strcmp(a->Name, b->Name);
}

WINPR_ATTR_NODISCARD
static int shadow_server_print_command_line_help(int argc, char** argv,
                                                 const COMMAND_LINE_ARGUMENT_A* largs)
{
	if ((argc < 1) || !largs || !argv)
		return -1;

	{
		char* path = winpr_GetConfigFilePath(TRUE, "SAM");
		printf("Usage: %s [options]\n", argv[0]);
		printf("\n");
		printf("Notes: By default NLA security is active.\n");
		printf("\tIn this mode a SAM database is required.\n");
		printf("\tProvide one with /sam-file:<file with path>\n");
		printf("\telse the default path %s is used.\n", path);
		printf("\tIf there is no existing SAM file authentication for all users will fail.\n");
		printf("\n\tIf authentication against PAM is desired, start with -sec-nla (requires "
		       "compiled in "
		       "support for PAM)\n\n");
		printf("Syntax:\n");
		printf("    /flag (enables flag)\n");
		printf("    /option:<value> (specifies option with value)\n");
		printf("    +toggle -toggle (enables or disables toggle, where '/' is a synonym of '+')\n");
		printf("\n");
		free(path);
	}

	// TODO: Sort arguments
	size_t nrArgs = 0;
	{
		const COMMAND_LINE_ARGUMENT_A* arg = largs;
		while (arg->Name != nullptr)
		{
			nrArgs++;
			arg++;
		}
		nrArgs++;
	}
	COMMAND_LINE_ARGUMENT_A* args_copy = calloc(nrArgs, sizeof(COMMAND_LINE_ARGUMENT_A));
	if (!args_copy)
		return -1;
	memcpy(args_copy, largs, nrArgs * sizeof(COMMAND_LINE_ARGUMENT_A));
	qsort(args_copy, nrArgs - 1, sizeof(COMMAND_LINE_ARGUMENT_A), command_line_compare);

	const COMMAND_LINE_ARGUMENT_A* arg = args_copy;

	int rc = -1;
	do
	{
		if (arg->Flags & COMMAND_LINE_VALUE_FLAG)
		{
			printf("    %s", "/");
			printf("%-20s\n", arg->Name);
			printf("\t%s\n", arg->Text);
		}
		else if ((arg->Flags & COMMAND_LINE_VALUE_REQUIRED) ||
		         (arg->Flags & COMMAND_LINE_VALUE_OPTIONAL))
		{
			printf("    %s", "/");

			if (arg->Format)
			{
				const size_t length = (strlen(arg->Name) + strlen(arg->Format) + 2);
				char* str = (char*)calloc(length + 1, sizeof(char));

				if (!str)
					goto fail;

				(void)sprintf_s(str, length + 1, "%s:%s", arg->Name, arg->Format);
				(void)printf("%-20s\n", str);
				free(str);
			}
			else
			{
				printf("%-20s\n", arg->Name);
			}

			printf("\t%s\n", arg->Text);
		}
		else if (arg->Flags & COMMAND_LINE_VALUE_BOOL)
		{
			const size_t length = strlen(arg->Name) + 32;
			char* str = calloc(length + 1, sizeof(char));

			if (!str)
				goto fail;

			(void)sprintf_s(str, length + 1, "%s (default:%s)", arg->Name,
			                arg->Default ? "on" : "off");
			(void)printf("    %s", arg->Default ? "-" : "+");
			(void)printf("%-20s\n", str);
			(void)printf("\t%s\n", arg->Text);

			free(str);
		}
	} while ((arg = CommandLineFindNextArgumentA(arg)) != nullptr);

	rc = 1;
fail:
	free(args_copy);
	return rc;
}

int shadow_server_command_line_status_print(rdpShadowServer* server, int argc, char** argv,
                                            int status, const COMMAND_LINE_ARGUMENT_A* cargs)
{
	WINPR_UNUSED(server);

	if (status == COMMAND_LINE_STATUS_PRINT_VERSION)
	{
		printf("FreeRDP version %s (git %s)\n", FREERDP_VERSION_FULL, FREERDP_GIT_REVISION);
		return COMMAND_LINE_STATUS_PRINT_VERSION;
	}
	else if (status == COMMAND_LINE_STATUS_PRINT_BUILDCONFIG)
	{
		printf("%s\n", freerdp_get_build_config());
		return COMMAND_LINE_STATUS_PRINT_BUILDCONFIG;
	}
	else if (status == COMMAND_LINE_STATUS_PRINT)
	{
		return COMMAND_LINE_STATUS_PRINT;
	}
	else if (status < 0)
	{
		if (shadow_server_print_command_line_help(argc, argv, cargs) < 0)
			return -1;

		return COMMAND_LINE_STATUS_PRINT_HELP;
	}

	return 1;
}

/* A whole number from min to max, nothing else */
WINPR_ATTR_NODISCARD
static BOOL shadow_server_parse_u32(const char* text, UINT32 min, UINT32 max, UINT32* value)
{
	WINPR_ASSERT(value);
	/* strtoull takes "" as 0 */
	if (!text || (*text == '\0'))
		return FALSE;

	char* end = nullptr;
	errno = 0;
	const unsigned long long parsed = strtoull(text, &end, 0);
	if ((errno != 0) || !end || (*end != '\0') || (parsed < min) || (parsed > max))
		return FALSE;
	*value = (UINT32)parsed;
	return TRUE;
}

/* /free-memory-after: minutes, up to a week, or seconds with an s behind them; 0 is never */
WINPR_ATTR_NODISCARD
static BOOL shadow_server_parse_idle(const char* text, UINT32* seconds)
{
	const UINT32 week = 7 * 24 * 60;
	const size_t length = text ? strlen(text) : 0;
	/* strtoull takes a sign and blanks */
	if ((length == 0) || (text[0] < '0') || (text[0] > '9'))
		return FALSE;
	if (text[length - 1] == 's')
	{
		char digits[16] = WINPR_C_ARRAY_INIT;
		if (length > sizeof(digits))
			return FALSE;
		memcpy(digits, text, length - 1);
		return shadow_server_parse_u32(digits, 0, week * 60, seconds);
	}
	UINT32 minutes = 0;
	if (!shadow_server_parse_u32(text, 0, week, &minutes))
		return FALSE;
	*seconds = minutes * 60;
	return TRUE;
}

/* The text after prefix, or nullptr when text does not start with it */
WINPR_ATTR_NODISCARD
static const char* shadow_server_after(const char* text, const char* prefix)
{
	const size_t length = strlen(prefix);
	return (strncmp(text, prefix, length) == 0) ? &text[length] : nullptr;
}

/* A bit rate given in kbit/s (1 to 1000000), stored in the unit of its field: unit 1 for kbit/s,
 * 1000 for bit/s */
WINPR_ATTR_NODISCARD
static BOOL shadow_server_parse_bitrate(const char* text, UINT32 unit, UINT32* value)
{
	UINT32 kbits = 0;
	if (!shadow_server_parse_u32(text, 1, 1000000, &kbits))
		return FALSE;
	*value = kbits * unit;
	return TRUE;
}

#if defined(WITH_GFX_AV1) || defined(WITH_GFX_AV2)
/* vbr, cbr, cq or q: the order of FREERDP_AV1_RATECONTROL and FREERDP_AV2_RATECONTROL */
WINPR_ATTR_NODISCARD
static BOOL shadow_server_parse_av_mode(const char* text, UINT32* mode)
{
	const char* names[] = { "vbr", "cbr", "cq", "q" };
	for (UINT32 x = 0; x < ARRAYSIZE(names); x++)
	{
		if (strcmp(text, names[x]) == 0)
		{
			*mode = x;
			return TRUE;
		}
	}
	return FALSE;
}
#endif

/* /codec:<codec>:<key>:<value>[,<codec>:<key>:<value>...], for the codecs built in:
 *   h264: rate-control:vbr|cqp, bitrate:<kbit/s>, qp:<0-51>
 *   av1: rate-control:vbr|cbr|cq|q, bitrate:<kbit/s>, cq-level:<0-63>, threads:<0-64>,
 *        cpu-used:<0-12>, tile-columns:<0-6> (log2), bit-depth:8|10 (left out: 8-bit unless a
 *        client names 10-bit; 10: 10-bit to every client that decodes it; 8: 8-bit for all, a
 *        client that names 10 is refused)
 *   av2: rate-control:vbr|cbr|cq|q, bitrate:<kbit/s>, qp:<0-255>, threads:<1-64>,
 *        cpu-used:<0-10>, tile-columns:<0-6> (log2), dpb-size:<1-16>, fixed-qp:on|off (on: every
 *        frame at qp, in q mode whatever rate-control says), bit-depth:8|10 (as av1's)
 *   hevc: rate-control:q|vbr, qp:<0-51> (8-bit scale), bitrate:<kbit/s>, bit-depth:8|10 (10: 10-bit
 * to the clients that decode it, 8-bit to the others; 8: 8-bit for every client) The same value
 * comes from FREERDP_SHADOW_CODEC (the environment, the configuration file). 0 for av1 cq-level and
 * threads and av2 qp is the library's own. Nothing changes unless the whole value is right. */
WINPR_ATTR_NODISCARD
static BOOL shadow_server_parse_codec(rdpShadowServer* server, const char* value)
{
	WINPR_ASSERT(server);

	H264_RATECONTROL_MODE h264Mode = server->h264RateControlMode;
	UINT32 h264BitRate = server->h264BitRate; /* bit/s */
	UINT32 h264QP = server->h264QP;
#if defined(WITH_GFX_AV1)
	UINT32 av1Mode = (UINT32)server->AV1RateControlMode;
	UINT32 av1BitRate = server->AV1BitRate; /* kbit/s */
	UINT32 av1CQLevel = server->AV1CQLevel;
	UINT32 av1Threads = server->AV1Threads;
	UINT32 av1Speed = server->AV1Speed;
	UINT32 av1TileColumns = server->AV1TileColumns;
	UINT32 av1BitDepth = server->AV1BitDepth;
#endif
#if defined(WITH_GFX_AV2)
	UINT32 av2Mode = (UINT32)server->AV2RateControlMode;
	UINT32 av2BitRate = server->AV2BitRate; /* kbit/s */
	UINT32 av2QP = server->AV2QP;
	UINT32 av2Threads = server->AV2Threads;
	UINT32 av2Speed = server->AV2Speed;
	UINT32 av2TileColumns = server->AV2TileColumns;
	UINT32 av2DpbSize = server->AV2DpbSize;
	BOOL av2FixedQP = server->AV2FixedQP;
	UINT32 av2BitDepth = server->AV2BitDepth;
#endif
#if defined(WITH_GFX_AZURE)
	FREERDP_HEVC_RATECONTROL hevcMode = server->HEVCRateControlMode;
	UINT32 hevcBitRate = server->HEVCBitRate; /* bit/s: the H.264 context's */
	UINT32 hevcQP = server->HEVCQP;
	UINT32 hevcBitDepth = server->HEVCBitDepth;
	BOOL hevcDepthGiven = FALSE;
#endif

	BOOL ok = (value != nullptr);
	size_t count = 0;
	char** args = ok ? CommandLineParseCommaSeparatedValues(value, &count) : nullptr;
	if (ok && !args)
		ok = FALSE;
	for (size_t x = 0; ok && (x < count); x++)
	{
		const char* cur = args[x];
		const char* rest = nullptr;
		const char* v = nullptr;
		if ((rest = shadow_server_after(cur, "h264:")) != nullptr)
		{
			if ((v = shadow_server_after(rest, "rate-control:")) != nullptr)
			{
				if (strcmp(v, "vbr") == 0)
					h264Mode = H264_RATECONTROL_VBR;
				else if (strcmp(v, "cqp") == 0)
					h264Mode = H264_RATECONTROL_CQP;
				else
					ok = FALSE;
			}
			else if ((v = shadow_server_after(rest, "bitrate:")) != nullptr)
				ok = shadow_server_parse_bitrate(v, 1000, &h264BitRate);
			else if ((v = shadow_server_after(rest, "qp:")) != nullptr)
				ok = shadow_server_parse_u32(v, 0, 51, &h264QP);
			else
				ok = FALSE;
		}
#if defined(WITH_GFX_AV1)
		else if ((rest = shadow_server_after(cur, "av1:")) != nullptr)
		{
			if ((v = shadow_server_after(rest, "rate-control:")) != nullptr)
				ok = shadow_server_parse_av_mode(v, &av1Mode);
			else if ((v = shadow_server_after(rest, "bitrate:")) != nullptr)
				ok = shadow_server_parse_bitrate(v, 1, &av1BitRate);
			else if ((v = shadow_server_after(rest, "cq-level:")) != nullptr)
				ok = shadow_server_parse_u32(v, 0, 63, &av1CQLevel);
			else if ((v = shadow_server_after(rest, "threads:")) != nullptr)
				ok = shadow_server_parse_u32(v, 0, 64, &av1Threads);
			else if ((v = shadow_server_after(rest, "cpu-used:")) != nullptr)
				ok = shadow_server_parse_u32(v, 0, 12, &av1Speed);
			else if ((v = shadow_server_after(rest, "tile-columns:")) != nullptr)
				ok = shadow_server_parse_u32(v, 0, 6, &av1TileColumns);
			else if ((v = shadow_server_after(rest, "bit-depth:")) != nullptr)
			{
				if (strcmp(v, "8") == 0)
					av1BitDepth = 8;
				else if (strcmp(v, "10") == 0)
					av1BitDepth = 10;
				else
					ok = FALSE;
			}
			else
				ok = FALSE;
		}
#endif
#if defined(WITH_GFX_AV2)
		else if ((rest = shadow_server_after(cur, "av2:")) != nullptr)
		{
			if ((v = shadow_server_after(rest, "rate-control:")) != nullptr)
				ok = shadow_server_parse_av_mode(v, &av2Mode);
			else if ((v = shadow_server_after(rest, "bitrate:")) != nullptr)
				ok = shadow_server_parse_bitrate(v, 1, &av2BitRate);
			else if ((v = shadow_server_after(rest, "qp:")) != nullptr)
				ok = shadow_server_parse_u32(v, 0, 255, &av2QP);
			else if ((v = shadow_server_after(rest, "threads:")) != nullptr)
				ok = shadow_server_parse_u32(v, 1, 64, &av2Threads);
			else if ((v = shadow_server_after(rest, "cpu-used:")) != nullptr)
				ok = shadow_server_parse_u32(v, 0, 10, &av2Speed);
			else if ((v = shadow_server_after(rest, "tile-columns:")) != nullptr)
				ok = shadow_server_parse_u32(v, 0, 6, &av2TileColumns);
			else if ((v = shadow_server_after(rest, "dpb-size:")) != nullptr)
				ok = shadow_server_parse_u32(v, 1, 16, &av2DpbSize);
			else if ((v = shadow_server_after(rest, "fixed-qp:")) != nullptr)
			{
				if (strcmp(v, "on") == 0)
					av2FixedQP = TRUE;
				else if (strcmp(v, "off") == 0)
					av2FixedQP = FALSE;
				else
					ok = FALSE;
			}
			else if ((v = shadow_server_after(rest, "bit-depth:")) != nullptr)
			{
				if (strcmp(v, "8") == 0)
					av2BitDepth = 8;
				else if (strcmp(v, "10") == 0)
					av2BitDepth = 10;
				else
					ok = FALSE;
			}
			else
				ok = FALSE;
		}
#endif
#if defined(WITH_GFX_AZURE)
		else if ((rest = shadow_server_after(cur, "hevc:")) != nullptr)
		{
			/* q (constant quality at qp) and vbr: the H.264 context the HEVC encoder runs in
			 * knows constant QP and VBR */
			if ((v = shadow_server_after(rest, "rate-control:")) != nullptr)
			{
				if (strcmp(v, "q") == 0)
					hevcMode = FREERDP_HEVC_Q;
				else if (strcmp(v, "vbr") == 0)
					hevcMode = FREERDP_HEVC_VBR;
				else
					ok = FALSE;
			}
			else if ((v = shadow_server_after(rest, "qp:")) != nullptr)
				ok = shadow_server_parse_u32(v, 0, 51, &hevcQP);
			else if ((v = shadow_server_after(rest, "bitrate:")) != nullptr)
				ok = shadow_server_parse_bitrate(v, 1000, &hevcBitRate);
			else if ((v = shadow_server_after(rest, "bit-depth:")) != nullptr)
			{
				hevcDepthGiven = TRUE;
				if (strcmp(v, "8") == 0)
					hevcBitDepth = 8;
				else if (strcmp(v, "10") == 0)
					hevcBitDepth = 10;
				else
					ok = FALSE;
			}
			else
				ok = FALSE;
		}
#endif
		else
			ok = FALSE; /* an unknown codec, or one not built in */
	}
	CommandLineParserFree(args);

	if (!ok)
		return FALSE;
#if defined(WITH_GFX_AV1)
	if ((av1BitDepth == 10) &&
	    !freerdp_codec_supported(nullptr, FREERDP_CODEC_AV1_I420_10BIT, TRUE))
	{
		WLog_ERR(TAG, "av1:bit-depth:10: this server has no 10-bit AV1 encoder (libaom built "
		              "without high bit depth, or no libaom), so it does not start: a bit depth "
		              "you name is never swapped for another. Use av1:bit-depth:8, or leave the "
		              "bit depth out (8-bit unless a client names 10).");
		return FALSE;
	}
#endif
#if defined(WITH_GFX_AV2)
	if ((av2BitDepth == 10) &&
	    !freerdp_codec_supported(nullptr, FREERDP_CODEC_AV2_I420_10BIT, TRUE))
	{
		WLog_ERR(TAG,
		         "av2:bit-depth:10: this server has no 10-bit AV2 encoder (no libavm encoder), "
		         "so it does not start: a bit depth you name is never swapped for another. "
		         "Use av2:bit-depth:8, or leave the bit depth out (8-bit unless a client "
		         "names 10).");
		return FALSE;
	}
#endif
#if defined(WITH_GFX_AZURE)
	/* a bit depth named is kept or the server does not start (the owner, 2026-12-02: "once
	 * specified, no fallback"); left out, 10-bit is a ceiling and an 8-bit encoder sends 8-bit */
	if (hevcDepthGiven && (hevcBitDepth == 10) &&
	    !freerdp_codec_supported(nullptr, FREERDP_CODEC_HEVC_I420_10BIT, TRUE))
	{
		WLog_ERR(TAG, "hevc:bit-depth:10: this server has no 10-bit HEVC encoder (VideoToolbox and "
		              "Media Foundation are 8-bit here; Kvazaar and x265 are not built in), so it "
		              "does not start: a bit depth you name is never swapped for another. Use "
		              "hevc:bit-depth:8, or leave the bit depth out to let the server choose.");
		return FALSE;
	}
#endif
	server->h264RateControlMode = h264Mode;
	server->h264BitRate = h264BitRate;
	server->h264QP = h264QP;
#if defined(WITH_GFX_AV1)
	server->AV1RateControlMode = (FREERDP_AV1_RATECONTROL)av1Mode;
	server->AV1BitRate = av1BitRate;
	server->AV1CQLevel = av1CQLevel;
	server->AV1Threads = av1Threads;
	server->AV1Speed = av1Speed;
	server->AV1TileColumns = av1TileColumns;
	server->AV1BitDepth = av1BitDepth;
#endif
#if defined(WITH_GFX_AV2)
	server->AV2RateControlMode = (FREERDP_AV2_RATECONTROL)av2Mode;
	server->AV2BitRate = av2BitRate;
	server->AV2QP = av2QP;
	server->AV2Threads = av2Threads;
	server->AV2Speed = av2Speed;
	server->AV2TileColumns = av2TileColumns;
	server->AV2DpbSize = av2DpbSize;
	server->AV2FixedQP = av2FixedQP;
	server->AV2BitDepth = av2BitDepth;
#endif
#if defined(WITH_GFX_AZURE)
	server->HEVCRateControlMode = hevcMode;
	server->HEVCBitRate = hevcBitRate;
	server->HEVCQP = hevcQP;
	server->HEVCBitDepth = hevcBitDepth;
	if (hevcDepthGiven && (hevcBitDepth == 8))
		WLog_INFO(TAG, "HEVC: 8-bit for every client (hevc:bit-depth:8)");
#endif
	return TRUE;
}

/* The GFX codecs by the names /gfx uses for them; the default order of
 * rdpShadowServer::GfxCodecOrder is list 3's codecs first (shadow_server_default_codec_order) */
static const struct
{
	const char* name;
	SHADOW_GFX_CODEC codec;
} shadow_gfx_codecs[] = {
	{ "av2", SHADOW_GFX_CODEC_AV2 },
	{ "av1", SHADOW_GFX_CODEC_AV1 },
	{ "hevc", SHADOW_GFX_CODEC_HEVC },
	{ "avc444", SHADOW_GFX_CODEC_AVC444 },
	{ "avc420", SHADOW_GFX_CODEC_AVC420 },
	{ "rfx", SHADOW_GFX_CODEC_RFX },
	{ "progressive", SHADOW_GFX_CODEC_PROGRESSIVE },
	{ "planar", SHADOW_GFX_CODEC_PLANAR },
};

/* Whether this build has the codec's encoder */
WINPR_ATTR_NODISCARD
static BOOL shadow_gfx_codec_built(SHADOW_GFX_CODEC codec)
{
	switch (codec)
	{
		case SHADOW_GFX_CODEC_AV2:
#if defined(WITH_GFX_AV2)
			return TRUE;
#else
			return FALSE;
#endif
		case SHADOW_GFX_CODEC_AV1:
#if defined(WITH_GFX_AV1)
			return TRUE;
#else
			return FALSE;
#endif
		case SHADOW_GFX_CODEC_HEVC:
#if defined(WITH_GFX_AZURE)
			return TRUE;
#else
			return FALSE;
#endif
		case SHADOW_GFX_CODEC_AVC444:
		case SHADOW_GFX_CODEC_AVC420:
#if defined(WITH_GFX_H264)
			return TRUE;
#else
			return FALSE;
#endif
		case SHADOW_GFX_CODEC_RFX:
		case SHADOW_GFX_CODEC_PROGRESSIVE:
		case SHADOW_GFX_CODEC_PLANAR:
			return TRUE;
		default:
			return FALSE;
	}
}

/* The codecs of list 3 (codec_system.c, SERVER_CODEC_ORDER: HEVC, AV1, AV2), then the others
 * in the table's order */
static size_t shadow_server_default_codec_order(SHADOW_GFX_CODEC* order, size_t size)
{
	size_t n = 0;
	const char* list = freerdp_codec_server_order();
	for (const char* p = list; p && *p;)
	{
		const char* comma = strchr(p, ',');
		const size_t len = comma ? (size_t)(comma - p) : strlen(p);
		for (size_t x = 0; x < ARRAYSIZE(shadow_gfx_codecs); x++)
		{
			const char* name = shadow_gfx_codecs[x].name;
			/* H.264 is the AVC444 and AVC420 entries */
			const BOOL match =
			    ((strlen(name) == len) && (_strnicmp(name, p, len) == 0)) ||
			    ((len == 5) && (_strnicmp(p, "H.264", 5) == 0) && (strncmp(name, "avc", 3) == 0));
			BOOL have = FALSE;
			for (size_t y = 0; y < n; y++)
				have |= order[y] == shadow_gfx_codecs[x].codec;
			if (match && !have && (n < size))
				order[n++] = shadow_gfx_codecs[x].codec;
		}
		p += len + (comma ? 1 : 0);
	}
	for (size_t x = 0; x < ARRAYSIZE(shadow_gfx_codecs); x++)
	{
		BOOL have = FALSE;
		for (size_t y = 0; y < n; y++)
			have |= order[y] == shadow_gfx_codecs[x].codec;
		if (!have && (n < size))
			order[n++] = shadow_gfx_codecs[x].codec;
	}
	return n;
}

/* The listed codecs first, then the others in the default order */
static void shadow_server_set_codec_order(rdpShadowServer* server, const SHADOW_GFX_CODEC* listed,
                                          size_t count)
{
	WINPR_ASSERT(server);
	WINPR_ASSERT(listed || (count == 0));

	SHADOW_GFX_CODEC defaults[ARRAYSIZE(shadow_gfx_codecs)] = WINPR_C_ARRAY_INIT;
	const size_t ndefaults = shadow_server_default_codec_order(defaults, ARRAYSIZE(defaults));
	size_t n = 0;
	for (size_t x = 0; (x < count) && (n < ARRAYSIZE(server->GfxCodecOrder)); x++)
		server->GfxCodecOrder[n++] = listed[x];
	for (size_t x = 0; x < ndefaults; x++)
	{
		BOOL found = FALSE;
		for (size_t y = 0; y < count; y++)
		{
			if (listed[y] == defaults[x])
				found = TRUE;
		}
		if (!found && (n < ARRAYSIZE(server->GfxCodecOrder)))
			server->GfxCodecOrder[n++] = defaults[x];
	}
	while (n < ARRAYSIZE(server->GfxCodecOrder))
		server->GfxCodecOrder[n++] = SHADOW_GFX_CODEC_NONE;
}

/* /gfx-codec-order:<name>[,<name>...]: it ranks the codecs, it does not switch any on. A name
 * /gfx does not know, a codec not built in or a name given twice is an error, and then the order
 * stays as it was. */
WINPR_ATTR_NODISCARD
static BOOL shadow_server_parse_codec_order(rdpShadowServer* server, const char* value)
{
	WINPR_ASSERT(server);
	if (!value)
		return FALSE;

	SHADOW_GFX_CODEC listed[ARRAYSIZE(shadow_gfx_codecs)] = WINPR_C_ARRAY_INIT;
	size_t count = 0;
	size_t argc = 0;
	char** args = CommandLineParseCommaSeparatedValues(value, &argc);
	BOOL ok = (args != nullptr) && (argc > 0);
	for (size_t x = 0; ok && (x < argc); x++)
	{
		SHADOW_GFX_CODEC codec = SHADOW_GFX_CODEC_NONE;
		for (size_t y = 0; y < ARRAYSIZE(shadow_gfx_codecs); y++)
		{
			if (_stricmp(args[x], shadow_gfx_codecs[y].name) == 0)
				codec = shadow_gfx_codecs[y].codec;
		}
		if ((codec == SHADOW_GFX_CODEC_NONE) || !shadow_gfx_codec_built(codec))
		{
			WLog_ERR(TAG, "/gfx-codec-order: '%s' is no codec of this build", args[x]);
			ok = FALSE;
			break;
		}
		for (size_t y = 0; y < count; y++)
		{
			if (listed[y] == codec)
			{
				WLog_ERR(TAG, "/gfx-codec-order: '%s' is given twice", args[x]);
				ok = FALSE;
			}
		}
		if (ok)
			listed[count++] = codec;
	}
	CommandLineParserFree(args);

	if (ok)
		shadow_server_set_codec_order(server, listed, count);
	return ok;
}

static void shadow_server_env_defaults(rdpShadowServer* server);
WINPR_ATTR_NODISCARD
static BOOL shadow_server_set_stats_ipc(rdpShadowServer* server, const char* value);

/* The configuration file, before the command line: /config-file:<path> (it must be readable), or
 * <config dir>/shadow/shadow.conf if there is one. Its settings come in under the environment's,
 * so the defaults are read again; the command line comes after them. */
WINPR_ATTR_NODISCARD
static BOOL shadow_server_load_config(rdpShadowServer* server, int argc, char** argv)
{
	const char* path = nullptr;
	for (int x = 1; argv && (x < argc); x++)
	{
		if (argv[x] && (strncmp(argv[x], "/config-file:", 13) == 0))
			path = &argv[x][13];
	}

	BOOL rc = FALSE;
	if (path)
		rc = shadow_config_load(path, TRUE);
	else
	{
		char* defaultPath = shadow_config_default_path();
		rc = shadow_config_load(defaultPath, FALSE);
		free(defaultPath);
	}
	if (rc)
	{
		(void)shadow_config_pass_env();
		shadow_server_env_defaults(server);
	}
	return rc;
}

/* /quic-web-host: a name or address as a URL holds it, nothing else (no scheme, port, path):
 * letters, digits, '-' and '.', or an IPv6 address in brackets */
WINPR_ATTR_NODISCARD
static BOOL shadow_web_host_ok(const char* v)
{
	const size_t n = v ? strlen(v) : 0;
	if ((n == 0) || (n > 63))
		return FALSE;
	if (v[0] == '[')
	{
		if ((n < 4) || (v[n - 1] != ']'))
			return FALSE;
		for (size_t x = 1; x + 1 < n; x++)
		{
			if (!isxdigit((unsigned char)v[x]) && (v[x] != ':') && (v[x] != '.'))
				return FALSE;
		}
		return TRUE;
	}
	for (size_t x = 0; x < n; x++)
	{
		if (!isalnum((unsigned char)v[x]) && (v[x] != '-') && (v[x] != '.'))
			return FALSE;
	}
	return TRUE;
}

int shadow_server_parse_command_line(rdpShadowServer* server, int argc, char** argv,
                                     COMMAND_LINE_ARGUMENT_A* cargs)
{
	int status = 0;
	DWORD flags = 0;
	const COMMAND_LINE_ARGUMENT_A* arg = nullptr;
	rdpSettings* settings = server->settings;

	if (!shadow_server_load_config(server, argc, argv))
		return COMMAND_LINE_ERROR;

	if ((argc < 2) || !argv || !cargs)
		return 1;

	CommandLineClearArgumentsA(cargs);
	flags = COMMAND_LINE_SEPARATOR_COLON;
	flags |= COMMAND_LINE_SIGIL_SLASH | COMMAND_LINE_SIGIL_PLUS_MINUS;
	status = CommandLineParseArgumentsA(argc, argv, cargs, flags, server, nullptr, nullptr);

	if (status < 0)
		return status;

	arg = cargs;
	errno = 0;

	do
	{
		if (!(arg->Flags & COMMAND_LINE_ARGUMENT_PRESENT))
			continue;

		CommandLineSwitchStart(arg) CommandLineSwitchCase(arg, "port")
		{
			long val = strtol(arg->Value, nullptr, 0);

			if ((errno != 0) || (val <= 0) || (val > UINT16_MAX))
				return fail_at(arg, COMMAND_LINE_ERROR);

			server->port = (DWORD)val;
		}
		CommandLineSwitchCase(arg, "ipc-socket")
		{
			/* /bind-address is incompatible */
			if (server->ipcSocket)
				return fail_at(arg, COMMAND_LINE_ERROR);
			server->ipcSocket = _strdup(arg->Value);

			if (!server->ipcSocket)
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "bind-address")
		{
			int rc = 0;
			size_t len = strlen(arg->Value) + sizeof(bind_address);
			/* /ipc-socket is incompatible */
			if (server->ipcSocket)
				return fail_at(arg, COMMAND_LINE_ERROR);
			server->ipcSocket = calloc(len, sizeof(CHAR));

			if (!server->ipcSocket)
				return fail_at(arg, COMMAND_LINE_ERROR);

			rc = _snprintf(server->ipcSocket, len, "%s%s", bind_address, arg->Value);
			if ((rc < 0) || ((size_t)rc != len - 1))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "may-view")
		{
			server->mayView = arg->Value != nullptr;
		}
		CommandLineSwitchCase(arg, "bitmap-compat")
		{
			server->SupportMultiRectBitmapUpdates = arg->Value == nullptr;
		}
		CommandLineSwitchCase(arg, "may-interact")
		{
			server->mayInteract = arg->Value != nullptr;
		}
		CommandLineSwitchCase(arg, "server-side-cursor")
		{
			server->ShowMouseCursor = arg->Value != nullptr;
		}
		CommandLineSwitchCase(arg, "mouse-relative")
		{
			const BOOL val = arg->Value != nullptr;
			if (!freerdp_settings_set_bool(settings, FreeRDP_MouseUseRelativeMove, val) ||
			    !freerdp_settings_set_bool(settings, FreeRDP_HasRelativeMouseEvent, val))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "max-connections")
		{
			errno = 0;
			unsigned long val = strtoul(arg->Value, nullptr, 0);

			if ((errno != 0) || (val > UINT32_MAX))
				return fail_at(arg, COMMAND_LINE_ERROR);
			server->maxClientsConnected = val;
		}
		CommandLineSwitchCase(arg, "rect")
		{
			char* p = nullptr;
			char* tok[4];
			long x = -1;
			long y = -1;
			long w = -1;
			long h = -1;
			char* str = _strdup(arg->Value);

			if (!str)
				return fail_at(arg, COMMAND_LINE_ERROR);

			tok[0] = p = str;
			p = strchr(p + 1, ',');

			if (!p)
			{
				free(str);
				return fail_at(arg, COMMAND_LINE_ERROR);
			}

			*p++ = '\0';
			tok[1] = p;
			p = strchr(p + 1, ',');

			if (!p)
			{
				free(str);
				return fail_at(arg, COMMAND_LINE_ERROR);
			}

			*p++ = '\0';
			tok[2] = p;
			p = strchr(p + 1, ',');

			if (!p)
			{
				free(str);
				return fail_at(arg, COMMAND_LINE_ERROR);
			}

			*p++ = '\0';
			tok[3] = p;
			x = strtol(tok[0], nullptr, 0);

			if (errno != 0)
				goto fail;

			y = strtol(tok[1], nullptr, 0);

			if (errno != 0)
				goto fail;

			w = strtol(tok[2], nullptr, 0);

			if (errno != 0)
				goto fail;

			h = strtol(tok[3], nullptr, 0);

			if (errno != 0)
				goto fail;

		fail:
			free(str);

			if ((x < 0) || (y < 0) || (w < 1) || (h < 1) || (errno != 0))
				return fail_at(arg, COMMAND_LINE_ERROR);

			if ((x > UINT16_MAX) || (y > UINT16_MAX) || (x + w > UINT16_MAX) ||
			    (y + h > UINT16_MAX))
				return fail_at(arg, COMMAND_LINE_ERROR);
			server->subRect.left = (UINT16)x;
			server->subRect.top = (UINT16)y;
			server->subRect.right = (UINT16)(x + w);
			server->subRect.bottom = (UINT16)(y + h);
			server->shareSubRect = TRUE;
		}
		CommandLineSwitchCase(arg, "auth")
		{
			server->authentication = arg->Value != nullptr;
		}
		CommandLineSwitchCase(arg, "remote-guard")
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_RemoteCredentialGuard,
			                               arg->Value != nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "restricted-admin")
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_RestrictedAdminModeSupported,
			                               arg->Value != nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "vmconnect")
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_VmConnectMode, arg->Value != nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "sec")
		{
			if (strcmp("rdp", arg->Value) == 0) /* Standard RDP */
			{
				if (!freerdp_settings_set_bool(settings, FreeRDP_RdpSecurity, TRUE))
					return fail_at(arg, COMMAND_LINE_ERROR);
				if (!freerdp_settings_set_bool(settings, FreeRDP_TlsSecurity, FALSE))
					return fail_at(arg, COMMAND_LINE_ERROR);
				if (!freerdp_settings_set_bool(settings, FreeRDP_NlaSecurity, FALSE))
					return fail_at(arg, COMMAND_LINE_ERROR);
				if (!freerdp_settings_set_bool(settings, FreeRDP_ExtSecurity, FALSE))
					return fail_at(arg, COMMAND_LINE_ERROR);
				if (!freerdp_settings_set_bool(settings, FreeRDP_UseRdpSecurityLayer, TRUE))
					return fail_at(arg, COMMAND_LINE_ERROR);
			}
			else if (strcmp("tls", arg->Value) == 0) /* TLS */
			{
				if (!freerdp_settings_set_bool(settings, FreeRDP_RdpSecurity, FALSE))
					return fail_at(arg, COMMAND_LINE_ERROR);
				if (!freerdp_settings_set_bool(settings, FreeRDP_TlsSecurity, TRUE))
					return fail_at(arg, COMMAND_LINE_ERROR);
				if (!freerdp_settings_set_bool(settings, FreeRDP_NlaSecurity, FALSE))
					return fail_at(arg, COMMAND_LINE_ERROR);
				if (!freerdp_settings_set_bool(settings, FreeRDP_ExtSecurity, FALSE))
					return fail_at(arg, COMMAND_LINE_ERROR);
			}
			else if (strcmp("nla", arg->Value) == 0) /* NLA */
			{
				if (!freerdp_settings_set_bool(settings, FreeRDP_RdpSecurity, FALSE))
					return fail_at(arg, COMMAND_LINE_ERROR);
				if (!freerdp_settings_set_bool(settings, FreeRDP_TlsSecurity, FALSE))
					return fail_at(arg, COMMAND_LINE_ERROR);
				if (!freerdp_settings_set_bool(settings, FreeRDP_NlaSecurity, TRUE))
					return fail_at(arg, COMMAND_LINE_ERROR);
				if (!freerdp_settings_set_bool(settings, FreeRDP_ExtSecurity, FALSE))
					return fail_at(arg, COMMAND_LINE_ERROR);
			}
			else if (strcmp("ext", arg->Value) == 0) /* NLA Extended */
			{
				if (!freerdp_settings_set_bool(settings, FreeRDP_RdpSecurity, FALSE))
					return fail_at(arg, COMMAND_LINE_ERROR);
				if (!freerdp_settings_set_bool(settings, FreeRDP_TlsSecurity, FALSE))
					return fail_at(arg, COMMAND_LINE_ERROR);
				if (!freerdp_settings_set_bool(settings, FreeRDP_NlaSecurity, FALSE))
					return fail_at(arg, COMMAND_LINE_ERROR);
				if (!freerdp_settings_set_bool(settings, FreeRDP_ExtSecurity, TRUE))
					return fail_at(arg, COMMAND_LINE_ERROR);
			}
			else
			{
				WLog_ERR(TAG, "unknown protocol security: %s", arg->Value);
				return fail_at(arg, COMMAND_LINE_ERROR_UNEXPECTED_VALUE);
			}
		}
		CommandLineSwitchCase(arg, "sec-rdp")
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_RdpSecurity, arg->Value != nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "sec-tls")
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_TlsSecurity, arg->Value != nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "sec-nla")
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_NlaSecurity, arg->Value != nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "sec-ext")
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_ExtSecurity, arg->Value != nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "sam-file")
		{
			if (!freerdp_settings_set_string(settings, FreeRDP_NtlmSamFile, arg->Value))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "log-level")
		{
			wLog* root = WLog_GetRoot();

			if (!WLog_SetStringLogLevel(root, arg->Value))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "log-filters")
		{
			if (!WLog_AddStringLogFilters(arg->Value))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "nsc")
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_NSCodec, arg->Value != nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "rfx")
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_RemoteFxCodec, arg->Value != nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "gfx")
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_SupportGraphicsPipeline,
			                               arg->Value != nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "codec")
		{
			if (!shadow_server_parse_codec(server, arg->Value))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
#if defined(WITH_RDPEUDP_SERVER)
		CommandLineSwitchCase(arg, "multitransport")
		{
			if ((arg->Value != nullptr) &&
			    !freerdp_settings_set_uint32(settings, FreeRDP_MultitransportFlags,
			                                 TRANSPORT_TYPE_UDP_FECR | SOFTSYNC_TCP_TO_UDP))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
#endif

#if defined(WITH_SHADOW_SESMAN_UDP)
		CommandLineSwitchCase(arg, "sesman-door")
		{
			if (arg->Value && !server->door)
			{
				server->door = shadow_door_new();
				if (!server->door)
					return fail_at(arg, COMMAND_LINE_ERROR);
			}
		}
#endif

#if defined(WITH_QUIC)
		CommandLineSwitchCase(arg, "quic")
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_QuicTransport, TRUE))
				return fail_at(arg, COMMAND_LINE_ERROR);
			server->quicSesman = arg->Value && (strcmp(arg->Value, "sesman") == 0);
			if (arg->Value && !server->quicSesman)
			{
				const long val = strtol(arg->Value, nullptr, 0);
				if ((errno != 0) || (val <= 0) || (val > UINT16_MAX) ||
				    !freerdp_settings_set_uint32(settings, FreeRDP_QuicPort, (UINT32)val))
					return fail_at(arg, COMMAND_LINE_ERROR);
			}
		}
		CommandLineSwitchCase(arg, "quic-address")
		{
			free(server->quicAddress);
			server->quicAddress = _strdup(arg->Value);
			if (!server->quicAddress)
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "quic-web")
		{
			/* origins, as browsers send them: scheme://host[:port], no path */
			if (!arg->Value || (strstr(arg->Value, "://") == nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR_UNEXPECTED_VALUE);
			if (!freerdp_settings_set_string(settings, FreeRDP_QuicWebTransportOrigins, arg->Value))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "quic-web-port")
		{
			errno = 0;
			const long val = arg->Value ? strtol(arg->Value, nullptr, 10) : 0;
			if ((errno != 0) || (val <= 0) || (val > UINT16_MAX))
				return fail_at(arg, COMMAND_LINE_ERROR_UNEXPECTED_VALUE);
			server->quicWebPort = (UINT32)val;
		}
		CommandLineSwitchCase(arg, "quic-web-host")
		{
			if (!shadow_web_host_ok(arg->Value))
				return fail_at(arg, COMMAND_LINE_ERROR_UNEXPECTED_VALUE);
			free(server->quicWebHost);
			server->quicWebHost = _strdup(arg->Value);
			if (!server->quicWebHost)
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "quic-cc")
		{
			/* the names quic.c knows (quic_cc_parse()): any other is refused here */
			if ((_stricmp(arg->Value, "bbr") != 0) && (_stricmp(arg->Value, "cubic") != 0) &&
			    (_stricmp(arg->Value, "reno") != 0))
				return fail_at(arg, COMMAND_LINE_ERROR_UNEXPECTED_VALUE);
			if (!freerdp_settings_set_string(settings, FreeRDP_QuicCongestionControl, arg->Value))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
#endif

		CommandLineSwitchCase(arg, "config-file")
		{
			/* read before the other options: shadow_server_load_config() */
		}
		CommandLineSwitchCase(arg, "gfx-client-order")
		{
			server->GfxFollowClientCapsOrder = (arg->Value != nullptr);
		}
		CommandLineSwitchCase(arg, "gfx-codec-order")
		{
			if (!shadow_server_parse_codec_order(server, arg->Value))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "gfx-stats-period")
		{
			UINT32 seconds = 0;
			if (!shadow_server_parse_u32(arg->Value, 0, 3600, &seconds))
				return fail_at(arg, COMMAND_LINE_ERROR);
			server->statsPeriod = seconds;
		}
		CommandLineSwitchCase(arg, "stats-ipc")
		{
			if (!shadow_server_set_stats_ipc(server, arg->Value))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
#if defined(WITH_GFX_AV1)
		CommandLineSwitchCase(arg, "codec-first")
		{
			/* the client's /codec-first, for the encoder */
			if (!freerdp_codec_first_valid(arg->Value))
				return fail_at(arg, COMMAND_LINE_ERROR_UNEXPECTED_VALUE);
			char* value = _strdup(arg->Value);
			if (!value)
				return fail_at(arg, COMMAND_LINE_ERROR_MEMORY);
			free(server->CodecFirst);
			server->CodecFirst = value;
		}
#endif
		CommandLineSwitchCase(arg, "framerate")
		{
			/* H.264 follows it too */
			UINT32 rate = 0;
			if (!shadow_server_parse_u32(arg->Value, 1, 120, &rate))
				return fail_at(arg, COMMAND_LINE_ERROR);
			server->maxFrameRate = rate;
			server->h264FrameRate = rate;
		}
		CommandLineSwitchCase(arg, "free-memory-after")
		{
			if (!shadow_server_parse_idle(arg->Value, &server->freeMemoryAfter))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "gfx-progressive")
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_GfxProgressive, arg->Value != nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
#if defined(WITH_GFX_AV1)
		CommandLineSwitchCase(arg, "gfx-av1")
		{
			BOOL parseFailed = FALSE;
			BOOL enabled = TRUE;
			UINT32 profile = freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV1Profile);
			if (arg->Value)
			{
				size_t count = 0;
				char** args = CommandLineParseCommaSeparatedValues(arg->Value, &count);
				WINPR_ASSERT(args || (count == 0));
				for (size_t x = 0; x < count; x++)
				{
					const char* cur = args[x];
					if (strncmp("profile:", cur, 8) == 0)
					{
						const char* val = &cur[8];
						if (strcmp("high", val) == 0)
							profile = 1;
						else if (strcmp("low", val) == 0)
							profile = 0;
						else
						{
							const unsigned long v = strtoul(val, nullptr, 0);
							if ((errno != 0) || (v >= UINT32_MAX))
							{
								parseFailed = TRUE;
								break;
							}
							else
								profile = WINPR_ASSERTING_INT_CAST(UINT32, v);
						}
					}
					else if (strcmp("off", cur) == 0)
					{
						enabled = FALSE;
					}
					else
					{
						parseFailed = TRUE;
						break;
					}
				}
				CommandLineParserFree(args);
			}
			if (parseFailed)
				return fail_at(arg, COMMAND_LINE_ERROR);
			if (!freerdp_settings_set_bool(settings, FreeRDP_GfxCodecAV1, enabled))
				return fail_at(arg, COMMAND_LINE_ERROR);
			if (!freerdp_settings_set_uint32(settings, FreeRDP_GfxCodecAV1Profile, profile))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
#endif
#if defined(WITH_GFX_AV2)
		CommandLineSwitchCase(arg, "gfx-av2")
		{
			BOOL parseFailed = FALSE;
			BOOL enabled = TRUE;
			UINT32 profile = freerdp_settings_get_uint32(settings, FreeRDP_GfxCodecAV2Profile);
			if (arg->Value)
			{
				size_t count = 0;
				char** args = CommandLineParseCommaSeparatedValues(arg->Value, &count);
				WINPR_ASSERT(args || (count == 0));
				for (size_t x = 0; x < count; x++)
				{
					const char* cur = args[x];
					if (strncmp("profile:", cur, 8) == 0)
					{
						const char* val = &cur[8];
						if (strcmp("high", val) == 0)
							profile = 1;
						else if (strcmp("low", val) == 0)
							profile = 0;
						else
						{
							const unsigned long v = strtoul(val, nullptr, 0);
							if ((errno != 0) || (v >= UINT32_MAX))
							{
								parseFailed = TRUE;
								break;
							}
							else
								profile = WINPR_ASSERTING_INT_CAST(UINT32, v);
						}
					}
					else if (strcmp("off", cur) == 0)
					{
						enabled = FALSE;
					}
					else
					{
						parseFailed = TRUE;
						break;
					}
				}
				CommandLineParserFree(args);
			}
			if (parseFailed)
				return fail_at(arg, COMMAND_LINE_ERROR);
			if (!freerdp_settings_set_bool(settings, FreeRDP_GfxCodecAV2, enabled))
				return fail_at(arg, COMMAND_LINE_ERROR);
			if (!freerdp_settings_set_uint32(settings, FreeRDP_GfxCodecAV2Profile, profile))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
#endif
		CommandLineSwitchCase(arg, "gfx-rfx")
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_RemoteFxCodec, arg->Value != nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "gfx-planar")
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_GfxPlanar, arg->Value != nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "gfx-avc420")
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_GfxH264, arg->Value != nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "gfx-avc444")
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_GfxAVC444v2, arg->Value != nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR);
			if (!freerdp_settings_set_bool(settings, FreeRDP_GfxAVC444, arg->Value != nullptr))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
#if defined(WITH_GFX_AZURE)
		CommandLineSwitchCase(arg, "gfx-hevc")
		{
			BOOL parseFailed = FALSE;
			BOOL enabled = TRUE;
			BOOL enabled444 = TRUE;
			BOOL named444 = FALSE;

			if (arg->Value)
			{
				size_t count = 0;
				char** args = CommandLineParseCommaSeparatedValues(arg->Value, &count);
				WINPR_ASSERT(args || (count == 0));
				for (size_t x = 0; x < count; x++)
				{
					const char* cur = args[x];
					if (_stricmp("on", cur) == 0)
					{
						enabled = TRUE;
						enabled444 = TRUE;
					}
					else if (_stricmp("i444", cur) == 0)
					{
						enabled = TRUE;
						enabled444 = TRUE;
						named444 = TRUE;
					}
					else if (_stricmp("i420", cur) == 0)
					{
						enabled = TRUE;
						enabled444 = FALSE;
					}
					else if (_stricmp("off", cur) == 0)
					{
						enabled = FALSE;
						enabled444 = FALSE;
					}
					else
					{
						parseFailed = TRUE;
						break;
					}
				}
				CommandLineParserFree(args);
			}
			if (parseFailed)
				return fail_at(arg, COMMAND_LINE_ERROR);
			/* 4:4:4 named is kept or the server does not start; /gfx-hevc (on) sends 4:4:4
			 * where it can, the server's choice */
			if (named444 && enabled444 &&
			    !freerdp_codec_supported(nullptr, FREERDP_CODEC_HEVC_I444, TRUE))
			{
				WLog_ERR(TAG, "/gfx-hevc:i444: this server has no HEVC 4:4:4 encoder (Kvazaar and "
				              "x265 are not built in), so it does not start: a chroma you name is "
				              "never swapped for another. Use /gfx-hevc:i420, or /gfx-hevc to let "
				              "the server choose.");
				return fail_at(arg, COMMAND_LINE_ERROR);
			}
			if (!freerdp_settings_set_bool(settings, FreeRDP_GfxCodecHEVC, enabled))
				return fail_at(arg, COMMAND_LINE_ERROR);
			if (!freerdp_settings_set_bool(settings, FreeRDP_GfxCodecHEVC444, enabled444))
				return fail_at(arg, COMMAND_LINE_ERROR);
			server->GfxHevc444Named = named444 && enabled444;
		}
#endif
		CommandLineSwitchCase(arg, "keytab")
		{
			if (!freerdp_settings_set_string(settings, FreeRDP_KerberosKeytab, arg->Value))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "ccache")
		{
			if (!freerdp_settings_set_string(settings, FreeRDP_KerberosCache, arg->Value))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchCase(arg, "tls-secrets-file")
		{
			if (!freerdp_settings_set_string(settings, FreeRDP_TlsSecretsFile, arg->Value))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		CommandLineSwitchDefault(arg)
		{
		}
		CommandLineSwitchEnd(arg)
	} while ((arg = CommandLineFindNextArgumentA(arg)) != nullptr);

	/* like the subsystems: a list, then exit */
	arg = CommandLineFindArgumentA(cargs, "codec-list");
	if (arg && (arg->Flags & COMMAND_LINE_ARGUMENT_PRESENT))
	{
		size_t count = 0;
#if defined(WITH_GFX_AV1)
		char** list = freerdp_av1_hardware_list(TRUE, &count);
		if (!list)
			return fail_at(arg, COMMAND_LINE_ERROR);
#endif
		size_t hevcCount = 0;
#if defined(WITH_GFX_AZURE)
		char** hevcList = freerdp_hevc_hardware_list(&hevcCount);
		if (!hevcList)
		{
#if defined(WITH_GFX_AV1)
			freerdp_av1_hardware_list_free(list, count);
#endif
			return fail_at(arg, COMMAND_LINE_ERROR);
		}
#endif
		if (count + hevcCount == 0)
			printf("no hardware video encoder\n");
		/* AV1's first, with the ids of /codec-first; then HEVC 4:2:0's, hardware first by itself */
#if defined(WITH_GFX_AV1)
		for (size_t x = 0; x < count; x++)
			printf("%s\n", list[x]);
		freerdp_av1_hardware_list_free(list, count);
#endif
#if defined(WITH_GFX_AZURE)
		for (size_t x = 0; x < hevcCount; x++)
			printf("%s\n", hevcList[x]);
		freerdp_hevc_hardware_list_free(hevcList, hevcCount);
#endif
		/* then every form, every encoder of its order with its answer (the same try as a
		 * session's): the loop's trace, so the software round shows too */
		const FREERDP_CODEC_FORM* forms = nullptr;
		const size_t nforms = freerdp_codec_forms(&forms);
		for (size_t f = 0; forms && (f < nforms); f++)
		{
			FREERDP_CODEC_PROBE_RESULT results[32] = WINPR_C_ARRAY_INIT;
			const size_t n =
			    freerdp_codec_encode_probe_form(&forms[f], results, ARRAYSIZE(results));
			printf("%s (form %" PRIu32 ") encoders, in order:\n", forms[f].name, forms[f].number);
			if (n == 0)
				printf("  none for this platform\n");
			for (size_t x = 0; (x < n) && (x < ARRAYSIZE(results)); x++)
			{
				const FREERDP_CODEC_PROBE_RESULT* r = &results[x];
				char label[128] = WINPR_C_ARRAY_INIT;
				printf("  - %s: %s%s%s\n",
				       freerdp_codec_label(r->backend, r->hardware, nullptr, label, sizeof(label)),
				       r->takes ? "yes" : "no", r->text[0] ? ", " : "", r->text);
			}
		}
		status = COMMAND_LINE_STATUS_PRINT;
	}

	/* like /codec-list: the quality floor of the hardware encoders, measured, then exit; no
	 * capture, no port, so it runs anywhere (an ssh session on Windows too) */
	arg = CommandLineFindArgumentA(cargs, "encode-floor");
	if (arg && (arg->Flags & COMMAND_LINE_ARGUMENT_PRESENT))
	{
		const char* tags[] = { SERVER_TAG("shadow.floor"), FREERDP_TAG("codec") };
		for (size_t x = 0; x < ARRAYSIZE(tags); x++)
		{
			wLog* log = WLog_Get(tags[x]);
			if (log && (WLog_GetLogLevel(log) > WLOG_INFO))
				(void)WLog_SetLogLevel(log, WLOG_INFO);
		}
		shadow_encode_floor_measure(server);
		status = COMMAND_LINE_STATUS_PRINT;
	}

	/* Before /monitors: the subsystem decides which monitors there are */
	arg = CommandLineFindArgumentA(cargs, "subsystem");

	if (arg && (arg->Flags & COMMAND_LINE_ARGUMENT_PRESENT))
	{
		if (arg->Flags & COMMAND_LINE_VALUE_PRESENT)
		{
			if (!shadow_subsystem_set_order(arg->Value))
				return fail_at(arg, COMMAND_LINE_ERROR);
		}
		else
		{
			shadow_subsystem_list();
			status = COMMAND_LINE_STATUS_PRINT;
		}
	}

	arg = CommandLineFindArgumentA(cargs, "monitors");

	if (arg && (arg->Flags & COMMAND_LINE_ARGUMENT_PRESENT))
	{
		UINT32 numMonitors = 0;
		MONITOR_DEF monitors[16] = WINPR_C_ARRAY_INIT;
		/* no desktop yet: nothing to count, the subsystem decides when it is there */
		numMonitors = server->door ? ARRAYSIZE(monitors)
		                           : shadow_enum_monitors(monitors, ARRAYSIZE(monitors));

		if ((arg->Flags & COMMAND_LINE_VALUE_PRESENT) && (_stricmp(arg->Value, "all") == 0))
			server->monitorsChoice = SHADOW_MONITORS_CHOICE_ALL;
		else if (arg->Flags & COMMAND_LINE_VALUE_PRESENT)
		{
			/* Select monitors. errno may hold anything from what ran before
			 * (enumerating the monitors makes system calls of its own) */
			errno = 0;
			long val = strtol(arg->Value, nullptr, 0);

			if ((val < 0) || (errno != 0) || ((UINT32)val >= numMonitors))
			{
				WLog_ERR(TAG, "no monitor '%s': there are %" PRIu32 " (/monitors lists them)",
				         arg->Value, numMonitors);
				status = COMMAND_LINE_STATUS_PRINT;
			}

			server->selectedMonitor = (UINT32)val;
			server->monitorsChoice = SHADOW_MONITORS_CHOICE_ONE;
		}
		else
		{
			/* List monitors */

			for (UINT32 index = 0; index < numMonitors; index++)
			{
				const MONITOR_DEF* monitor = &monitors[index];
				const INT64 width = monitor->right - monitor->left + 1;
				const INT64 height = monitor->bottom - monitor->top + 1;
				WLog_INFO(
				    TAG, "      %s [%" PRIu32 "] %" PRId64 "x%" PRId64 "\t+%" PRId32 "+%" PRId32 "",
				    (monitor->flags == 1) ? "*" : " ", index, width, height, monitor->left,
				    monitor->top);
			}

			status = COMMAND_LINE_STATUS_PRINT;
		}
	}

	/* If we want to disable authentication we need to ensure that NLA security
	 * is not activated. Only TLS and RDP security allow anonymous login.
	 */
	if (!server->authentication && !freerdp_settings_get_bool(settings, FreeRDP_VmConnectMode))
	{
		if (!freerdp_settings_set_bool(settings, FreeRDP_NlaSecurity, FALSE))
			return COMMAND_LINE_ERROR;
		if (!freerdp_settings_set_bool(settings, FreeRDP_ExtSecurity, FALSE))
			return COMMAND_LINE_ERROR;
	}
	return status;
}

/* the client threads end: FALSE when one still runs after ms (INFINITE: never) */
static BOOL shadow_server_wait_clients(rdpShadowServer* server, DWORD ms)
{
	const UINT64 start = GetTickCount64();
	while (InterlockedCompareExchange(&server->clientThreads, 0, 0) > 0)
	{
		if ((ms != INFINITE) && (GetTickCount64() - start >= ms))
			return FALSE;
		Sleep(10);
	}
	return TRUE;
}

/* rdpShadowServer::socketState */
#define SHADOW_SOCKET_GONE 0
#define SHADOW_SOCKET_THERE 1
#define SHADOW_SOCKET_AWAY 2

/* a local socket (/ipc-socket) and no address to bind to */
WINPR_ATTR_NODISCARD
static BOOL shadow_server_is_local(const rdpShadowServer* server)
{
	return server->ipcSocket && (strncmp(bind_address, server->ipcSocket,
	                                     strnlen(bind_address, sizeof(bind_address))) != 0);
}

/* the local socket's name while no login may find it */
WINPR_ATTR_NODISCARD
static char* shadow_server_away_path(const rdpShadowServer* server)
{
	char* path = nullptr;
	size_t len = 0;
	return (winpr_asprintf(&path, &len, "%s.away", server->ipcSocket) > 0) ? path : nullptr;
}

/* The socket keeps listening under another name, so that the very same one can come back: a second
 * listener would leave the logins that already wait in the first one behind. */
void shadow_server_desktop_ends(rdpShadowServer* server, BOOL ends)
{
	if (!server || !shadow_server_is_local(server))
		return;
	char* away = shadow_server_away_path(server);
	if (!away)
		return;

	EnterCriticalSection(&server->lock);
	if (server->socketState == (ends ? SHADOW_SOCKET_THERE : SHADOW_SOCKET_AWAY))
	{
		/* What a server that crashed left under the other name is replaced. The socket's own name
		 * is taken back only when it is free: a socket there now is another server's. */
		const BOOL moved =
		    ends ? winpr_MoveFileEx(server->ipcSocket, away, MOVEFILE_REPLACE_EXISTING)
		         : winpr_MoveFileEx(away, server->ipcSocket, 0);
		if (moved)
		{
			server->socketState = ends ? SHADOW_SOCKET_AWAY : SHADOW_SOCKET_THERE;
#if defined(WITH_SHADOW_SESMAN_UDP)
			shadow_sesman_udp_hold_quic(server, ends);
#endif
			WLog_INFO(TAG, "%s",
			          ends ? "the desktop is about to end: a login waits for the next one"
			               : "the desktop is still there: logins again");
		}
		else if (ends)
			WLog_WARN(TAG, "cannot rename %s (error %" PRIu32 "): a login may still come here",
			          server->ipcSocket, GetLastError());
		else
			WLog_WARN(TAG,
			          "the desktop is still there, but %s is not free (error %" PRIu32
			          "): this server takes no login any more",
			          server->ipcSocket, GetLastError());
	}
	LeaveCriticalSection(&server->lock);
	free(away);
}

void shadow_server_sharing_closed(rdpShadowServer* server)
{
	if (!server)
		return;
	(void)InterlockedExchange(&server->sharingClosed, 1);
	(void)SetEvent(server->StopEvent);
}

/* the server ends: its local socket goes for good, under the name it has now and no other */
static void shadow_server_drop_socket(rdpShadowServer* server)
{
	if (!shadow_server_is_local(server))
		return;
	EnterCriticalSection(&server->lock);
	if (server->socketState == SHADOW_SOCKET_THERE)
		(void)winpr_DeleteFile(server->ipcSocket);
	else if (server->socketState == SHADOW_SOCKET_AWAY)
	{
		char* away = shadow_server_away_path(server);
		if (away)
			(void)winpr_DeleteFile(away);
		free(away);
	}
	server->socketState = SHADOW_SOCKET_GONE;
	LeaveCriticalSection(&server->lock);
}

/* the desktop's half of the start: what is shared, and how */
WINPR_ATTR_NODISCARD
static BOOL shadow_server_make_screen(rdpShadowServer* server);

#if defined(WITH_SHADOW_SESMAN_UDP)
/* The session manager's desktop is there: what a server that starts beside its desktop does before
 * its first client. On the server's thread: nobody is accepted meanwhile, and the clients that are
 * here wait after their login, or are not logged in yet and use the door's subsystem. */
WINPR_ATTR_NODISCARD
static BOOL shadow_server_open_desktop(rdpShadowServer* server, const SesmanDoorDesktop* desktop)
{
	const UINT64 start = GetTickCount64();
	if (!shadow_subsystem_set_env("FREERDP_SHADOW_MUTTER_VIRTUAL", desktop->size) ||
	    !shadow_subsystem_set_env("FREERDP_SHADOW_HEADLESS", desktop->headless ? "1" : "") ||
	    !shadow_subsystem_set_env("WAYLAND_DISPLAY", desktop->wayland))
		return FALSE;

	server->subsystem = shadow_subsystem_new();
	if (!server->subsystem)
	{
		server->subsystem = shadow_door_subsystem(server->door);
		return FALSE;
	}
	if ((shadow_subsystem_init(server->subsystem, server) < 0) ||
	    !shadow_server_make_screen(server))
		return FALSE;
#if defined(WITH_SHADOW_CAMERA)
	if (!shadow_camera_server_start(server))
		return FALSE;
#endif
	if (shadow_subsystem_start(server->subsystem) < 0)
		return FALSE;
	/* from here on it takes clients as every server does */
	freerdp_listener_door_quic(server->listener, FALSE);
	WLog_INFO(TAG, "the desktop is open after %" PRIu64 " ms", GetTickCount64() - start);
	return TRUE;
}

/* TRUE when the desktop is open, FALSE when the server ends */
WINPR_ATTR_NODISCARD
static BOOL shadow_server_at_the_door(rdpShadowServer* server)
{
	freerdp_listener* listener = server->listener;
	rdpShadowDoor* door = server->door;
	BOOL opened = FALSE;
	while (TRUE)
	{
		HANDLE events[MAXIMUM_WAIT_OBJECTS] = WINPR_C_ARRAY_INIT;
		DWORD nCount = 0;
		events[nCount++] = server->StopEvent;
		HANDLE told = shadow_door_event(door);
		if (told)
			events[nCount++] = told;
		const DWORD count =
		    listener->GetEventHandles(listener, &events[nCount], ARRAYSIZE(events) - nCount);
		if (count == 0)
			break;
		nCount += count;

		/* the session manager may never come: looked at now and then */
		const DWORD status =
		    WaitForMultipleObjects(nCount, events, FALSE, told ? SHADOW_DOOR_LOOK_MS : 1000);
		if ((status == WAIT_FAILED) || (status == WAIT_OBJECT_0))
			break;

		SesmanDoorDesktop desktop;
		const SHADOW_DOOR_NEWS news = shadow_door_check(door, GetTickCount64(), &desktop);
		if (news == SHADOW_DOOR_OVER)
		{
			WLog_INFO(TAG, "no session manager at the door: this server ends");
			break;
		}
		/* clients come on this thread only: none is lost */
		if (told && (status == WAIT_TIMEOUT) && (ArrayList_Count(server->clients) == 0) &&
		    shadow_door_is_replaced("/proc/self/exe"))
		{
			WLog_INFO(TAG, "an update replaced this program and nobody is connected: this server "
			               "ends, the session manager starts the new one");
			break;
		}
		if (news == SHADOW_DOOR_GO)
		{
			opened = shadow_server_open_desktop(server, &desktop);
			if (!opened)
				WLog_ERR(TAG, "the desktop could not be opened: this server ends");
			break;
		}

		if (!listener->CheckFileDescriptor(listener))
		{
			WLog_ERR(TAG, "Failed to check FreeRDP file descriptor");
			break;
		}
		/* after the clients that had come */
		if (news == SHADOW_DOOR_LEAVE)
		{
			if (!shadow_sesman_udp_has_clients(server))
			{
				WLog_INFO(TAG, "another user logged in and nobody is connected here: this server "
				               "ends, QUIC is theirs");
				break;
			}
			WLog_INFO(TAG, "another user logged in, but a client is connected here: QUIC stays");
		}
		shadow_sesman_udp_check_quic(server);
	}
	shadow_door_opened(door, opened);
	return opened;
}
#endif

WINPR_ATTR_NODISCARD
static DWORD WINAPI shadow_server_thread(LPVOID arg)
{
	rdpShadowServer* server = (rdpShadowServer*)arg;
	BOOL running = TRUE;
	DWORD status = 0;
	freerdp_listener* listener = server->listener;
	if (shadow_subsystem_start(server->subsystem) < 0)
		running = FALSE;
#if defined(WITH_SHADOW_SESMAN_UDP)
	/* without a desktop: the same loop, until the session manager says that it is there */
	if (running && server->door)
		running = shadow_server_at_the_door(server);
#endif

	while (running)
	{
		HANDLE events[MAXIMUM_WAIT_OBJECTS] = WINPR_C_ARRAY_INIT;
		DWORD nCount = 0;
		events[nCount++] = server->StopEvent;
		nCount += listener->GetEventHandles(listener, &events[nCount], ARRAYSIZE(events) - nCount);

		if (nCount <= 1)
		{
			WLog_ERR(TAG, "Failed to get FreeRDP file descriptor");
			break;
		}

		status = WaitForMultipleObjects(nCount, events, FALSE, INFINITE);

		switch (status)
		{
			case WAIT_FAILED:
			case WAIT_OBJECT_0:
				running = FALSE;
				break;

			default:
			{
				if (!listener->CheckFileDescriptor(listener))
				{
					WLog_ERR(TAG, "Failed to check FreeRDP file descriptor");
					running = FALSE;
				}
				else
				{
#if defined(WITH_SHADOW_SESMAN_UDP)
					shadow_sesman_udp_check_quic(server);
#endif
#ifdef _WIN32
					Sleep(100); /* FIXME: listener event handles */
#endif
				}
			}
			break;
		}
	}

	/* The desktop closed the sharing, and why may take a few seconds to find out. Nobody sees or
	 * types anything meanwhile: the clients' sessions end now, only their connections wait for the
	 * reason. A login finds no server and waits for the next one, which can't start before this
	 * one is gone (they are the same unit of the user's systemd). */
	const BOOL closed = InterlockedCompareExchange(&server->sharingClosed, 0, 0) != 0;
	if (closed)
	{
		(void)InterlockedExchange(&server->endReason, SHADOW_END_REASON_PENDING);
		shadow_client_end_sessions(server);
		const int ended = shadow_client_boardcast_quit(server, 0);
		shadow_server_drop_socket(server);
#if defined(WITH_SHADOW_SESMAN_UDP)
		shadow_sesman_udp_hold_quic(server, TRUE);
#endif
		WLog_INFO(TAG, "the desktop closed the sharing: %d session(s) end", ended);
	}

	/* The desktop's user logged off: the clients are told. Closing the listener ends every QUIC
	 * connection, so that waits until they were told; nobody accepts a new client meanwhile. */
	const UINT32 reason = shadow_subsystem_end_reason(server->subsystem);
	if (reason != ERRINFO_SUCCESS)
	{
		WLog_INFO(TAG, "the server ends, its clients are told why: %s",
		          freerdp_get_error_info_string(reason));
		(void)InterlockedExchange(&server->endReason, WINPR_ASSERTING_INT_CAST(LONG, reason));
		/* its local socket goes at once: whoever looks for a server there (the session manager, for
		 * a login that comes this soon) must not find one that ends */
		shadow_server_drop_socket(server);
	}
	else
	{
		/* no new client, and a QUIC client is told at once (CONNECTION_CLOSE) */
		listener->Close(listener);
		shadow_server_drop_socket(server);
		(void)InterlockedExchange(&server->endReason, 0);
	}

	/* Signal to the clients that server is being stopped and wait for them to disconnect, with
	 * the subsystem they use still there. One that hangs (a connection that takes nothing more)
	 * does not keep the subsystem from ending: it locks an unlocked screen again and gives the
	 * desktop its monitors back. */
	const int clients = closed ? 0 : shadow_client_boardcast_quit(server, 0);
	if (clients > 0)
		WLog_INFO(TAG, "the server stops: %d client(s) told to go", clients);
	const BOOL gone = shadow_server_wait_clients(server, SHADOW_STOP_CLIENTS_MS);
	if (!gone)
		WLog_WARN(TAG, "%" PRId32 " client(s) still there after %d ms, the sharing ends first",
		          server->clientThreads, SHADOW_STOP_CLIENTS_MS);
	if (reason != ERRINFO_SUCCESS)
		listener->Close(listener);
	shadow_subsystem_stop(server->subsystem);
	if (!gone)
		shadow_server_wait_clients(server, INFINITE);

	ExitThread(0);
	return 0;
}

#if defined(WITH_QUIC)
/* one QUIC socket on host and qport (every address for nullptr); a failure says who holds it */
WINPR_ATTR_NODISCARD
static BOOL shadow_quic_open_port(rdpShadowServer* server, const char* host, UINT32 qport)
{
	if (server->listener->OpenQuic &&
	    server->listener->OpenQuic(server->listener, host, (UINT16)qport, server->settings))
	{
		server->quicOpen = TRUE;
		return TRUE;
	}

	char holder[512] = WINPR_C_ARRAY_INIT;
	if (shadow_udp_port_holder((UINT16)qport, holder, sizeof(holder)))
		WLog_WARN(TAG, "QUIC: UDP %s:%" PRIu32 " cannot be opened: held by %s",
		          host ? host : "*", qport, holder);
	else
		WLog_WARN(TAG, "QUIC: UDP %s:%" PRIu32 " cannot be opened", host ? host : "*", qport);
	return FALSE;
}

/* 0 (bare /quic): the TCP port, one port for TCP, RDP-UDP and QUIC (libfreerdp shares a port
 * its TCP listener uses) */
WINPR_ATTR_NODISCARD
static BOOL shadow_quic_open(rdpShadowServer* server, const char* host)
{
	const UINT32 qport = freerdp_settings_get_uint32(server->settings, FreeRDP_QuicPort);
	return shadow_quic_open_port(server, host, (qport != 0) ? qport : server->port);
}
#endif

WINPR_ATTR_NODISCARD
static BOOL open_port(rdpShadowServer* server, const char* address)
{
	/* no address: every interface */
	char host[256] = WINPR_C_ARRAY_INIT;
	if (address && !shadow_bind_address_host(address, host, sizeof(host)))
	{
		WLog_ERR(TAG,
		         "bind-address '%s': not an address (an IPv6 one is [<address>], nothing after "
		         "the ])",
		         address);
		return FALSE;
	}

	const BOOL status =
	    server->listener->Open(server->listener, address ? host : nullptr, (UINT16)server->port);
	if (!status)
	{
		WLog_ERR(TAG,
		         "Problem creating TCP listener on %s port %" PRIu32
		         " (Port already used or insufficient permissions?)",
		         address ? address : "every address", server->port);
	}

#if defined(WITH_QUIC)
	/* a QUIC socket on each address TCP listens on (every address without /bind-address) */
	if (status && freerdp_settings_get_bool(server->settings, FreeRDP_QuicTransport) &&
	    !shadow_quic_open(server, address ? host : nullptr))
		return FALSE;
#endif

	return status;
}

#if defined(WITH_QUIC)
/* /ipc-socket (a session manager's): TCP comes through the socket, QUIC straight to this server,
 * on /quic-address's entries (the session manager's own addresses) or every address. The session
 * manager starts this server for a TCP connection, so a client's first connection is TCP. A port
 * another server holds costs QUIC on that address, not the session. */
static void shadow_quic_open_ipc(rdpShadowServer* server)
{
	if (!freerdp_settings_get_bool(server->settings, FreeRDP_QuicTransport))
		return;
	if (server->quicSesman)
	{
		/* claimed with the first connection the session manager relays (shadow_client.c) */
		WLog_INFO(TAG, "QUIC: through the session manager's UDP port, from its first connection");
		return;
	}
	if (!server->quicAddress)
	{
		(void)shadow_quic_open(server, nullptr);
		return;
	}

	size_t count = 0;
	char** entries = CommandLineParseCommaSeparatedValues(server->quicAddress, &count);
	for (size_t x = 0; entries && (x < count); x++)
	{
		char host[256] = WINPR_C_ARRAY_INIT;
		if (!shadow_bind_address_host(entries[x], host, sizeof(host)))
		{
			WLog_WARN(TAG, "/quic-address '%s': not an address, no QUIC there", entries[x]);
			continue;
		}
		(void)shadow_quic_open(server, host);
	}
	CommandLineParserFree(entries);
	if (!server->quicOpen)
		WLog_WARN(TAG, "QUIC: no address could be opened: this server takes TCP only");
}
#endif

#if defined(WITH_GFX_AZURE)
/* /gfx-hevc (on): the chroma of a client that leaves it open, 4:4:4 whenever an encoder makes it,
 * its encoder hardware first (the owner, 2026-12-02; shadow_gfx_hevc_open_444), said once, with
 * why */
static void shadow_server_hevc_open_chroma(rdpShadowServer* server)
{
	WINPR_ASSERT(server);
	const rdpSettings* settings = server->settings;
	server->GfxHevcOpen444 = FALSE;
	if (!freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC))
		return;
	if (!freerdp_settings_get_bool(settings, FreeRDP_GfxCodecHEVC444))
	{
		WLog_INFO(TAG, "HEVC open chroma: 4:2:0, %s",
		          shadow_gfx_hevc_chroma_why_str(SHADOW_HEVC_CHROMA_SERVER_CEILING));
		return;
	}

	const char* name444 = nullptr;
	const char* name420 = nullptr;
	BOOL hw444 = FALSE;
	BOOL hw420 = FALSE;
	const BOOL any444 = shadow_encoder_hevc_probe(TRUE, &name444, &hw444);
	const BOOL any420 = shadow_encoder_hevc_probe(FALSE, &name420, &hw420);
	if (!any420)
	{
		WLog_INFO(TAG, "HEVC open chroma: none, no HEVC encoder here");
		return;
	}
	server->GfxHevcOpen444 = shadow_gfx_hevc_open_444(any444);
	if (server->GfxHevc444Named)
	{
		WLog_INFO(TAG, "HEVC open chroma: 4:4:4, %s, %s %s",
		          shadow_gfx_hevc_chroma_why_str(SHADOW_HEVC_CHROMA_SERVER_NAMED),
		          name444 ? name444 : "no encoder", hw444 ? "hardware" : "software");
		return;
	}
	if (!any444)
	{
		WLog_INFO(TAG, "HEVC open chroma: 4:2:0, %s, %s %s",
		          shadow_gfx_hevc_chroma_why_str(SHADOW_HEVC_CHROMA_NO_ENCODER), name420,
		          hw420 ? "hardware" : "software");
		return;
	}

	/* 4:4:4 here (any444): the runtime choice is its encoder, hardware first; a hardware encoder
	 * of 4:2:0 alone does not lower the chroma ("HEVC open chroma: 4:4:4, runtime choice, Kvazaar
	 * software (VideoToolbox hardware makes 4:2:0 only, not less than 4:4:4)") */
	char why[160] = WINPR_C_ARRAY_INIT;
	if (!hw444 && hw420)
		(void)_snprintf(why, sizeof(why), " (%s hardware makes 4:2:0 only, not less than 4:4:4)",
		                name420);
	else if (!hw444)
		(void)_snprintf(why, sizeof(why), " (no hardware HEVC encoder)");
	WLog_INFO(TAG, "HEVC open chroma: 4:4:4, runtime choice, %s %s%s", name444,
	          hw444 ? "hardware" : "software", why);
}
#endif

static BOOL shadow_server_make_screen(rdpShadowServer* server)
{
#if defined(WITH_GFX_AZURE)
	shadow_server_hevc_open_chroma(server);
#endif
	/* what this server can encode, probed in the background: never on a client's path, never a
	 * reason not to start */
	if (!shadow_abilities_start(server))
		WLog_WARN(TAG, "abilities: no probe thread, the server tells none");
	/* the admin's /monitors kept: a client's pick of screens stays within it */
	if (!shadow_screens_pick_new(server))
		WLog_WARN(TAG, "screens: no memory for a client's pick, picks are refused");
	server->screen = shadow_screen_new(server);

	if (!server->screen)
	{
		WLog_ERR(TAG, "screen_new failed");
		return FALSE;
	}

	server->capture = shadow_capture_new(server);

	if (!server->capture)
	{
		WLog_ERR(TAG, "capture_new failed");
		return FALSE;
	}
	return TRUE;
}

int shadow_server_start(rdpShadowServer* server)
{
	BOOL ipc = 0;
	BOOL status = 0;
	WSADATA wsaData;

	if (!server)
		return -1;

	if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0)
		return -1;

#ifndef _WIN32
	(void)signal(SIGPIPE, SIG_IGN);
#endif
	/* without a desktop (/sesman-door) there is nothing to share yet */
	if (!server->door && !shadow_server_make_screen(server))
		return -1;

	/* a socket that cannot open costs the counters, not the session: a session manager's
	 * servers share one configuration file, and a fixed path there opens for one of them only */
	if (server->statsIpcPath && !server->statsIpc)
	{
		char path[512] = WINPR_C_ARRAY_INIT;
		char error[512] = WINPR_C_ARRAY_INIT;
		BOOL ok = TRUE;
		if (*server->statsIpcPath != '\0')
			(void)_snprintf(path, sizeof(path), "%s", server->statsIpcPath);
		else
			ok = shadow_stats_ipc_default_path(path, sizeof(path), error, sizeof(error));
		if (ok)
			server->statsIpc = shadow_stats_ipc_open(path, error, sizeof(error));
		if (server->statsIpc)
			WLog_INFO(TAG, "the GFX counters go to %s (" SHADOW_STATS_IPC_SCHEMA " %u)", path,
			          SHADOW_STATS_IPC_VERSION);
		else
			WLog_ERR(TAG, "/stats-ipc: %s; the server runs without it", error);
	}

	/* Bind magic:
	 *
	 * empty                 ... bind TCP all
	 * <local path>          ... bind local (IPC)
	 * bind-socket,<address> ... bind TCP to specified interface
	 */
	ipc = shadow_server_is_local(server);
	if (!ipc)
	{
		size_t count = 0;

		char** ptr = CommandLineParseCommaSeparatedValuesEx(nullptr, server->ipcSocket, &count);
		if (!ptr || (count <= 1))
		{
			if (server->ipcSocket == nullptr)
			{
				if (!open_port(server, nullptr))
				{
					CommandLineParserFree(ptr);
					return -1;
				}
			}
			else
			{
				CommandLineParserFree(ptr);
				return -1;
			}
		}

		WINPR_ASSERT(ptr || (count == 0));
		for (size_t x = 1; x < count; x++)
		{
			BOOL success = open_port(server, ptr[x]);
			if (!success)
			{
				CommandLineParserFree(ptr);
				return -1;
			}
		}
		CommandLineParserFree(ptr);
	}
	else
	{
		status = server->listener->OpenLocal(server->listener, server->ipcSocket);
		server->socketState = status ? SHADOW_SOCKET_THERE : SHADOW_SOCKET_GONE;

		if (!status)
		{
			WLog_ERR(TAG, "Problem creating local socket listener. (Port already used or "
			              "insufficient permissions?)");
			return -1;
		}

#if defined(WITH_QUIC)
		shadow_quic_open_ipc(server);
#endif
	}

#if defined(WITH_SHADOW_CAMERA)
	/* before the first client: the camera shows its still from the start */
	if (!server->door && !shadow_camera_server_start(server))
		return -1;
#endif

	if (!(server->thread =
	          CreateThread(nullptr, 0, shadow_server_thread, (void*)server, 0, nullptr)))
	{
		return -1;
	}

	return 0;
}

int shadow_server_stop(rdpShadowServer* server)
{
	if (!server)
		return -1;

	if (server->thread)
	{
		(void)SetEvent(server->StopEvent);
		(void)WaitForSingleObject(server->thread, INFINITE);
		(void)CloseHandle(server->thread);
		server->thread = nullptr;
		if (server->listener && server->listener->Close)
			server->listener->Close(server->listener);
	}
	/* after the clients (the server thread waited for them): none reads it any more */
	shadow_abilities_stop(server);

#if defined(WITH_SHADOW_CAMERA)
	shadow_camera_server_stop(server);
#endif

	if (server->screen)
	{
		shadow_screen_free(server->screen);
		server->screen = nullptr;
	}

	if (server->capture)
	{
		shadow_capture_free(server->capture);
		server->capture = nullptr;
	}

	return 0;
}

WINPR_ATTR_NODISCARD
static int shadow_server_init_config_path(rdpShadowServer* server)
{
	if (!server->ConfigPath)
	{
		char* configHome = freerdp_settings_get_config_path();

		if (configHome)
		{
			if (!server->door && !winpr_PathFileExists(configHome) &&
			    !winpr_PathMakePath(configHome, nullptr))
			{
				WLog_ERR(TAG, "Failed to create directory '%s'", configHome);
				free(configHome);
				return -1;
			}

			server->ConfigPath = configHome;
		}
	}

	if (!server->ConfigPath)
		return -1; /* no usable config path */

	return 1;
}

/* how long a start waits for another one that makes the certificate and its key */
#define SHADOW_CERT_WAIT_MS 10000

#if defined(WITH_WINPR_TOOLS)
/* a new certificate and its key in folder, an empty one: makecert writes over what is there */
WINPR_ATTR_NODISCARD
static BOOL shadow_server_make_certificate(const char* folder, WINPR_ATTR_UNUSED void* arg)
{
	BOOL rc = FALSE;
	char* makecert_argv[6] = { "makecert", "-rdp", "-live", "-silent", "-y", "5" };

	WINPR_STATIC_ASSERT(ARRAYSIZE(makecert_argv) <= INT_MAX);
	const size_t makecert_argc = ARRAYSIZE(makecert_argv);

	MAKECERT_CONTEXT* makecert = makecert_context_new();
	if (!makecert)
		return FALSE;

	if (makecert_context_process(makecert, (int)makecert_argc, makecert_argv) < 0)
		goto out_fail;
	if (makecert_context_set_output_file_name(makecert, "shadow") != 1)
		goto out_fail;
	if (makecert_context_output_certificate_file(makecert, folder) != 1)
		goto out_fail;
	if (makecert_context_output_private_key_file(makecert, folder) != 1)
		goto out_fail;
	rc = TRUE;
out_fail:
	makecert_context_free(makecert);
	return rc;
}
#endif

/* FALSE, with the one sentence that says why, unless the certificate and its key are there and
 * belong together: with any others no client could connect securely, and nobody would know why.
 * Neither there: the first start, both are made. */
WINPR_ATTR_NODISCARD
static BOOL shadow_server_certificate_pair(const char* folder, WINPR_ATTR_UNUSED BOOL door)
{
	SHADOW_CERT_PAIR pair = WINPR_C_ARRAY_INIT;
#if defined(WITH_WINPR_TOOLS)
	const SHADOW_CERT_PAIR_MAKER maker = { .make = shadow_server_make_certificate,
		                                   .waitMs = SHADOW_CERT_WAIT_MS };
	/* at the door none is made: a new one would be a new question for every client that knows the
	 * user's, which a home that is not open yet only hides */
	if (door)
		shadow_cert_pair_check(folder, &pair);
	else
		shadow_cert_pair_ensure(folder, &maker, &pair);
#else
	shadow_cert_pair_check(folder, &pair);
#endif
	if (pair.unlocked)
		WLog_WARN(TAG, "the folder %s can't be locked", folder);

	char text[2048] = WINPR_C_ARRAY_INIT;
	if (!shadow_cert_pair_text(folder, &pair, text, sizeof(text)))
		return TRUE;
	WLog_ERR(TAG, "%s", text);
	return FALSE;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_server_read_pem(rdpShadowServer* server)
{
	BOOL rc = FALSE;
	WINPR_ASSERT(server);

	rdpSettings* settings = server->settings;
	WINPR_ASSERT(settings);

	{
		rdpPrivateKey* key = freerdp_key_new_from_file_enc(server->PrivateKeyFile, nullptr);
		if (!key)
		{
			WLog_ERR(TAG, "Private Key PEM %s invalid, aborting", server->PrivateKeyFile);
			return FALSE;
		}

		if (!freerdp_settings_set_pointer_len(settings, FreeRDP_RdpServerRsaKey, key, 1))
		{
			WLog_ERR(TAG, "Private Key PEM %s valid, but some properties failed to be extracted",
			         server->PrivateKeyFile);
			return FALSE;
		}
	}
	{
		rdpCertificate* cert = freerdp_certificate_new_from_file(server->CertificateFile);
		if (!cert)
		{
			WLog_ERR(TAG, "Certificate PEM %s invalid, aborting", server->CertificateFile);
			return FALSE;
		}

		if (!freerdp_settings_set_pointer_len(settings, FreeRDP_RdpServerCertificate, cert, 1))
			goto out_fail;

		if (!freerdp_certificate_is_rdp_security_compatible(cert))
		{
			if (!freerdp_settings_set_bool(settings, FreeRDP_UseRdpSecurityLayer, FALSE))
				goto out_fail;
			if (!freerdp_settings_set_bool(settings, FreeRDP_RdpSecurity, FALSE))
				goto out_fail;
		}
	}
	rc = TRUE;

out_fail:
	if (!rc)
		WLog_ERR(TAG, "Certificate PEM %s valid, but some properties failed to be extracted",
		         server->CertificateFile);
	return rc;
}

/* the server's TLS key and its folder: its user's only, whatever the umask it was started
 * with (a key another local user reads lets that user answer as this host) */
static BOOL shadow_server_cert_private(const char* path, BOOL dir)
{
	switch (shadow_cert_file_private(path, dir))
	{
		case SHADOW_CERT_FILE_TIGHTENED:
			WLog_INFO(TAG, "%s %s was open to other users: now only this user's",
			          dir ? "the folder" : "the key", path);
			return TRUE;
		case SHADOW_CERT_FILE_FAILED:
			WLog_WARN(TAG, "%s %s is open to other users and cannot be made private",
			          dir ? "the folder" : "the key", path);
			return FALSE;
		case SHADOW_CERT_FILE_KEPT:
		default:
			return TRUE;
	}
}

WINPR_ATTR_NODISCARD
static BOOL shadow_server_init_certificate(rdpShadowServer* server)
{
	char* filepath = nullptr;
	BOOL ret = FALSE;

	WINPR_ASSERT(server);

	/* at the door nothing is made in the user's home: it may not be the real one yet */
	if (!server->door && !winpr_PathFileExists(server->ConfigPath) &&
	    !winpr_PathMakePath(server->ConfigPath, nullptr))
	{
		WLog_ERR(TAG, "Failed to create directory '%s'", server->ConfigPath);
		return FALSE;
	}

	if (!(filepath = GetCombinedPath(server->ConfigPath, "shadow")))
		return FALSE;

	if (!server->door && !winpr_PathFileExists(filepath) && !winpr_PathMakePath(filepath, nullptr))
	{
		if (!winpr_PathMakePath(filepath, nullptr))
		{
			WLog_ERR(TAG, "Failed to create directory '%s'", filepath);
			goto out_fail;
		}
	}

	/* before a key is written in it: a new key is never readable by others, not even for a
	 * moment */
	(void)shadow_server_cert_private(filepath, TRUE);

	server->CertificateFile = GetCombinedPath(filepath, SHADOW_CERT_PAIR_CRT);
	server->PrivateKeyFile = GetCombinedPath(filepath, SHADOW_CERT_PAIR_KEY);

	if (!server->CertificateFile || !server->PrivateKeyFile)
		goto out_fail;

	if (!shadow_server_certificate_pair(filepath, server->door != nullptr))
		goto out_fail;

	(void)shadow_server_cert_private(server->PrivateKeyFile, FALSE);
	ret = shadow_server_read_pem(server);

out_fail:
	free(filepath);
	return ret;
}

WINPR_ATTR_NODISCARD
static BOOL shadow_server_check_peer_restrictions(freerdp_listener* listener)
{
	WINPR_ASSERT(listener);

	rdpShadowServer* server = (rdpShadowServer*)listener->info;
	WINPR_ASSERT(server);

#if defined(WITH_SHADOW_SESMAN_UDP)
	if (server->door &&
	    !shadow_door_has_room(server->door,
	                          WINPR_ASSERTING_INT_CAST(size_t, ArrayList_Count(server->clients))))
	{
		WLog_WARN(TAG, "%d clients wait at the door already: a new one is refused",
		          SHADOW_DOOR_CLIENTS_MAX);
		return FALSE;
	}
#endif

	if (server->maxClientsConnected > 0)
	{
		const size_t count = ArrayList_Count(server->clients);
		if (count >= server->maxClientsConnected)
		{
			WLog_WARN(TAG, "connection limit [%" PRIuz "] reached, discarding client",
			          server->maxClientsConnected);
			return FALSE;
		}
	}
	return TRUE;
}

/* /quic-web: the browsers' certificates kept beside the server's own
 * (<config>/shadow/webtransport), a year ahead, so a page's saved list holds across restarts
 * (libfreerdp/core/wtcerts.h) */
WINPR_ATTR_NODISCARD
static BOOL shadow_server_init_webtransport(rdpShadowServer* server)
{
	rdpSettings* settings = server->settings;
	const char* origins = freerdp_settings_get_string(settings, FreeRDP_QuicWebTransportOrigins);
	const char* dir = freerdp_settings_get_string(settings, FreeRDP_QuicWebTransportCertDir);
	if (!origins || !origins[0] || (dir && dir[0]))
		return TRUE;
	char* path = GetCombinedPathV(server->ConfigPath, "shadow%cwebtransport", PathGetSeparatorA(0));
	const BOOL ok =
	    path && freerdp_settings_set_string(settings, FreeRDP_QuicWebTransportCertDir, path);
	free(path);
	return ok;
}

int shadow_server_init(rdpShadowServer* server)
{
	int status = 0;
	if (!winpr_InitializeSSL(WINPR_SSL_INIT_DEFAULT))
		return -1;
	if (!WTSRegisterWtsApiFunctionTable(FreeRDP_InitWtsApi()))
		return -1;

	if (!(server->clients = ArrayList_New(TRUE)))
		goto fail;

	if (!(server->StopEvent = CreateEvent(nullptr, TRUE, FALSE, nullptr)))
		goto fail;

	if (!InitializeCriticalSectionAndSpinCount(&(server->lock), 4000))
		goto fail;

	status = shadow_server_init_config_path(server);

	if (status < 0)
		goto fail;

	if (!shadow_server_init_certificate(server))
		goto fail;

	if (!shadow_server_init_webtransport(server))
		goto fail;

	server->listener = freerdp_listener_new();

	if (!server->listener)
		goto fail;

	server->listener->info = (void*)server;
	server->listener->CheckPeerAcceptRestrictions = shadow_server_check_peer_restrictions;
	server->listener->PeerAccepted = shadow_client_accepted;
	server->clipboard = shadow_clipboard_new(server);

#if defined(WITH_SHADOW_SESMAN_UDP)
	if (server->door)
	{
		if (!server->authentication || !server->quicSesman || !shadow_server_is_local(server))
		{
			WLog_ERR(TAG, "/sesman-door needs /ipc-socket, /quic:sesman and the login");
			goto fail;
		}
		server->subsystem = shadow_door_subsystem(server->door);
	}
	else
#endif
		server->subsystem = shadow_subsystem_new();

	if (!server->subsystem)
		goto fail;

	status = shadow_subsystem_init(server->subsystem, server);
	if (status < 0)
		goto fail;

	return status;

fail:
	shadow_server_uninit(server);
	WLog_ERR(TAG, "Failed to initialize shadow server");
	return -1;
}

int shadow_server_uninit(rdpShadowServer* server)
{
	if (!server)
		return -1;

	shadow_server_stop(server);
#if defined(WITH_SHADOW_SESMAN_UDP)
	/* the door's subsystem is the door's */
	if (server->door && (server->subsystem == shadow_door_subsystem(server->door)))
		server->subsystem = nullptr;
	shadow_door_free(server->door);
	server->door = nullptr;
#endif
	shadow_subsystem_uninit(server->subsystem);
	shadow_subsystem_free(server->subsystem);
	server->subsystem = nullptr;
	shadow_clipboard_free(server->clipboard);
	server->clipboard = nullptr;
	freerdp_listener_free(server->listener);
	server->listener = nullptr;
	free(server->CertificateFile);
	server->CertificateFile = nullptr;
	free(server->PrivateKeyFile);
	server->PrivateKeyFile = nullptr;
	free(server->ConfigPath);
	server->ConfigPath = nullptr;
	DeleteCriticalSection(&(server->lock));
	(void)CloseHandle(server->StopEvent);
	server->StopEvent = nullptr;
	ArrayList_Free(server->clients);
	server->clients = nullptr;
	/* last: the clients are gone (shadow_server_stop() waited for them) */
	shadow_stats_ipc_free(server->statsIpc);
	server->statsIpc = nullptr;
	return 1;
}

/* A setting from the environment, or its default when unset or out of range */
WINPR_ATTR_NODISCARD
static UINT32 shadow_server_env_u32(const char* name, UINT32 value, UINT32 min, UINT32 max)
{
	const char* text = getenv(name);
	if (!text || (*text == '\0'))
		return value;

	char* end = nullptr;
	errno = 0;
	const unsigned long long parsed = strtoull(text, &end, 10);
	if ((errno != 0) || !end || (*end != '\0') || (parsed < min) || (parsed > max))
	{
		WLog_WARN(TAG,
		          "%s=%s%s is not a number from %" PRIu32 " to %" PRIu32 ": %" PRIu32 " instead",
		          name, text, shadow_config_origin(name), min, max, value);
		return value;
	}
	return (UINT32)parsed;
}

#if defined(WITH_GFX_AV2)
WINPR_ATTR_NODISCARD
static UINT32 shadow_server_cpus(void)
{
	SYSTEM_INFO sysInfo = WINPR_C_ARRAY_INIT;
	GetNativeSystemInfo(&sysInfo);
	return (sysInfo.dwNumberOfProcessors > 0) ? sysInfo.dwNumberOfProcessors : 1;
}
#endif

/* The encoders' settings, all in one place: the best quality per bit measured on screen content
 * (1600x900 4:4:4, a terminal still and scrolling, video in a window and full screen).
 * AV1, constrained quality: as sharp as the quality setting while the picture is cheap, the
 * target bit rate as a ceiling when it is busy: quality most, limited by the bandwidth (12
 * Mbit/s). Text keeps its quality at any ceiling from 4 Mbit/s up (47 dB, about 230 kbit/s still
 * and 720 scrolling); the ceiling decides video. A busy second went 4 to 6 % over it. AV2,
 * constant quality: the same quantizer whatever the picture costs (see below).
 * /codec changes them (FREERDP_SHADOW_CODEC in the environment or the configuration file). */
static void shadow_server_encoder_defaults(rdpShadowServer* server)
{
	WINPR_ASSERT(server);
	/* VBR at 10 Mbit/s and 30 fps */
	server->h264RateControlMode = H264_RATECONTROL_VBR;
	server->h264BitRate = 10000000;
	server->h264FrameRate = 30;
	server->h264QP = 0;
#if defined(WITH_GFX_AV1)
	/* libaom: cq-level 16 under 12 Mbit/s, cpu-used 10, rows on up to 4 threads (0), 4 tile
	 * columns: the threads write the bitstream side by side (2560x1440 full motion, 8 threads:
	 * libaom's serial part 18-20 -> 13-13.5 ms a frame, no seams, the same bytes; 8 columns
	 * were slower again) */
	server->AV1RateControlMode = FREERDP_AV1_CQ;
	server->AV1BitRate = 12000;
	server->AV1CQLevel = 16;
	server->AV1Threads = 0;
	server->AV1Speed = 10;
	server->AV1TileColumns = 2;
#endif
#if defined(WITH_GFX_AZURE)
	/* constant quality first (QP 22: about 47 dB PSNR on screen content with Kvazaar ultrafast,
	 * the encoder probe of 2026-11-30); bitrate applies to vbr. 10-bit to the clients that
	 * decode it (his word: 10-bit by default), 8-bit to the others. */
	server->HEVCBitRate = 500000;
	server->HEVCRateControlMode = FREERDP_HEVC_Q;
	server->HEVCQP = 22;
	server->HEVCBitDepth = 10;
#endif
#if defined(WITH_GFX_AV2)
	/* libavm: constant quality (q) at qp 120, cpu-used 10, 4 threads on 2 tile columns, 4
	 * reference frames (libavm keeps 8, each a whole frame in 16 bits: 4 saves about 100 MB at
	 * 1080p in 4:4:4). q 120 is the setting in daily use (q 140 before it, sharper now); cq at
	 * qp 100 under 10 Mbit/s, the default before, let busy frames go up to qp 118 and blurred
	 * them. In q mode libavm reads no bit rate (the same bytes at 3000 and 10000 kbit/s, libavm
	 * 060f61204): the target only counts for cq, vbr and cbr. */
	server->AV2RateControlMode = FREERDP_AV2_Q;
	server->AV2BitRate = 10000;
	server->AV2QP = 120;
	server->AV2Threads = MIN(4, shadow_server_cpus());
	server->AV2Speed = 10;
	server->AV2TileColumns = 1;
	server->AV2DpbSize = 4;
	/* the key and golden frames finer, as libavm codes them in q mode */
	server->AV2FixedQP = FALSE;
#endif
}

/* FREERDP_SHADOW_CODEC, /codec's value: the configuration file's keys first, the environment's
 * over them (the command line's /codec comes after both). A wrong value changes nothing and is
 * logged with where it came from. */
static void shadow_server_env_codec(rdpShadowServer* server)
{
	WINPR_ASSERT(server);

	const char* name = "FREERDP_SHADOW_CODEC";
	const char* origin = "";
	const char* fileValue = shadow_config_file_value(name, &origin);
	if (fileValue && !shadow_server_parse_codec(server, fileValue))
		WLog_WARN(TAG, "%s=%s%s is not a /codec value: passed over", name, fileValue, origin);
	// NOLINTNEXTLINE(concurrency-mt-unsafe)
	const char* envValue = getenv(name);
	/* the file's own value is in the environment too when the environment had none */
	if (envValue && (*envValue != '\0') && !(fileValue && (strcmp(envValue, fileValue) == 0)) &&
	    !shadow_server_parse_codec(server, envValue))
		WLog_WARN(TAG, "%s=%s is not a /codec value: passed over", name, envValue);
}

/* /stats-ipc's value: nothing or "on" the default path, "off" none, else the path */
WINPR_ATTR_NODISCARD
static BOOL shadow_server_set_stats_ipc(rdpShadowServer* server, const char* value)
{
	WINPR_ASSERT(server);
	if (value && (_stricmp(value, "off") == 0))
	{
		free(server->statsIpcPath);
		server->statsIpcPath = nullptr;
		return TRUE;
	}
	const BOOL byDefault = !value || (*value == '\0') || (_stricmp(value, "on") == 0);
	char* path = _strdup(byDefault ? "" : value);
	if (!path)
		return FALSE;
	free(server->statsIpcPath);
	server->statsIpcPath = path;
	return TRUE;
}

/* The settings with an environment variable (and so a line in the configuration file) */
static void shadow_server_env_defaults(rdpShadowServer* server)
{
	WINPR_ASSERT(server);
	shadow_server_encoder_defaults(server);
	shadow_server_env_codec(server);
	shadow_server_set_codec_order(server, nullptr, 0);

	/* /gfx-stats-period: write the counters of each client every so many seconds; 0 (the default):
	 * only when their logger is at DEBUG or TRACE */
	server->statsPeriod = shadow_server_env_u32("FREERDP_SHADOW_GFX_STATS_PERIOD", 0, 0, 3600);

	/* /gfx-client-order: the client's order of its GFX capability sets, on unless 0 */
	server->GfxFollowClientCapsOrder =
	    shadow_server_env_u32("FREERDP_SHADOW_GFX_CLIENT_ORDER", 1, 0, 1) != 0;

	/* /framerate's value, for a server started with no command line of its own (a session
	 * manager's); a wrong one is logged and the rates stay each their own */
	server->maxFrameRate = shadow_server_env_u32("FREERDP_SHADOW_FRAMERATE", 0, 1, 120);

	/* /stats-ipc's value: off unless set */
	// NOLINTNEXTLINE(concurrency-mt-unsafe)
	const char* statsIpc = getenv("FREERDP_SHADOW_STATS_IPC");
	if (statsIpc && (*statsIpc != '\0') && !shadow_server_set_stats_ipc(server, statsIpc))
		WLog_WARN(TAG, "FREERDP_SHADOW_STATS_IPC=%s: out of memory, no stats socket", statsIpc);
	if (server->maxFrameRate > 0)
		server->h264FrameRate = server->maxFrameRate;

	const char* name = "FREERDP_SHADOW_GFX_CODEC_ORDER";
	const char* order = getenv(name);
	if (order && (*order != '\0') && !shadow_server_parse_codec_order(server, order))
		WLog_WARN(TAG, "%s=%s%s is not a codec order: the default one instead", name, order,
		          shadow_config_origin(name));
}

rdpShadowServer* shadow_server_new(void)
{
	rdpShadowServer* server = nullptr;
	server = (rdpShadowServer*)calloc(1, sizeof(rdpShadowServer));

	if (!server)
		return nullptr;

	server->SupportMultiRectBitmapUpdates = TRUE;
	server->port = 3389;
	server->mayView = TRUE;
	server->mayInteract = TRUE;
	/* the GPU's H.264 encoder first, behind the quality floor (the decided encode order,
	 * 2026-12-04; was FALSE): the encoder order line names it, or why it was passed by */
	server->h264HwAccel = TRUE;
	server->authentication = TRUE;
	shadow_server_env_defaults(server);
	server->settings = freerdp_settings_new(FREERDP_SETTINGS_SERVER_MODE);
	/* The graphics pipeline (and with it AV1, AV2, H.264, progressive) unless -gfx: libfreerdp's
	 * server settings leave it off by default, and a session manager starts the shadow server
	 * without /gfx, so its clients got bitmaps only */
	if (!server->settings ||
	    !freerdp_settings_set_bool(server->settings, FreeRDP_SupportGraphicsPipeline, TRUE) ||
	    /* No UDP unless /multitransport: libfreerdp's settings offer it by default, and a client
	     * that is invited to a tunnel nobody listens for waits 3 s for it, at every connection */
	    !freerdp_settings_set_uint32(server->settings, FreeRDP_MultitransportFlags, 0))
	{
		freerdp_settings_free(server->settings);
		free(server);
		return nullptr;
	}
	return server;
}

void shadow_server_free(rdpShadowServer* server)
{
	if (!server)
		return;

	free(server->ipcSocket);
	server->ipcSocket = nullptr;
	free(server->quicAddress);
	server->quicAddress = nullptr;
	free(server->quicWebHost);
	server->quicWebHost = nullptr;
	free(server->statsIpcPath);
	server->statsIpcPath = nullptr;
	free(server->CodecFirst);
	server->CodecFirst = nullptr;
	freerdp_settings_free(server->settings);
	server->settings = nullptr;
	shadow_screens_pick_free(server);
	free(server);
}
