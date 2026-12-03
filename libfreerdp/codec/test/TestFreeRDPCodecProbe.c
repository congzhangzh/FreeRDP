/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * The codec check asks questions: its answers are no warnings or errors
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

#include <stdio.h>
#include <string.h>

#include <winpr/wlog.h>

#include <freerdp/codecs.h>

static size_t g_loud = 0;
static size_t g_encoderChecks = 0;
static char g_first[512] = WINPR_C_ARRAY_INIT;

static BOOL log_message(const wLogMessage* msg)
{
	if (msg && msg->TextString &&
	    (strcmp(msg->TextString, "codec check: which codecs this build encodes") == 0))
		g_encoderChecks++;
	if (!msg || (msg->Level < WLOG_WARN) || (msg->Level > WLOG_FATAL))
		return TRUE;
	if (g_loud++ == 0)
		(void)snprintf(g_first, sizeof(g_first), "%s: %s",
		               msg->FunctionName ? msg->FunctionName : "?",
		               msg->TextString ? msg->TextString : "");
	return TRUE;
}

static BOOL log_capture(void)
{
	wLog* root = WLog_GetRoot();
	if (!WLog_SetLogLevel(root, WLOG_DEBUG) ||
	    !WLog_SetLogAppenderType(root, WLOG_APPENDER_CALLBACK))
		return FALSE;
	wLogAppender* appender = WLog_GetLogAppender(root);
	wLogCallbacks callbacks = WINPR_C_ARRAY_INIT;
	callbacks.message = log_message;
	return appender && WLog_ConfigureAppender(appender, "callbacks", &callbacks);
}

/* A server asks at every connection which codecs this build encodes and decodes. A codec the
 * build has no backend for is an answer, not a failure: before, a host whose FFmpeg had no HEVC
 * decoder logged "Failed to find libav HEVC codec" four times as ERROR at every connection.
 * A client asks only which codecs it decodes: that makes no encoder (before, a client built with
 * AV1 but not libaom logged "AV1 encoder requires libaom" twice as ERROR at every start). */
int TestFreeRDPCodecProbe(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);

	if (!log_capture())
	{
		(void)fprintf(stderr, "the log could not be captured\n");
		return -1;
	}

	const FreeRDP_CodecFlags flags[] = {
		FREERDP_CODEC_INTERLEAVED,     FREERDP_CODEC_PLANAR,     FREERDP_CODEC_NSCODEC,
		FREERDP_CODEC_REMOTEFX,        FREERDP_CODEC_CLEARCODEC, FREERDP_CODEC_ALPHACODEC,
		FREERDP_CODEC_PROGRESSIVE,     FREERDP_CODEC_AVC420,     FREERDP_CODEC_AVC444,
#if defined(WITH_GFX_AV1)
		FREERDP_CODEC_AV1_I420,        FREERDP_CODEC_AV1_I444,
#endif
#if defined(WITH_GFX_AV2)
		FREERDP_CODEC_AV2_I420,        FREERDP_CODEC_AV2_I444,
#endif
#if defined(WITH_GFX_AZURE)
		FREERDP_CODEC_HEVC_I420,       FREERDP_CODEC_HEVC_I444,  FREERDP_CODEC_HEVC_I420_10BIT,
		FREERDP_CODEC_HEVC_I444_10BIT,
#endif
	};

	/* a client's questions first: decoders only, no encoder made */
	for (size_t x = 0; x < ARRAYSIZE(flags); x++)
	{
		const BOOL decoder = freerdp_codec_supported(nullptr, flags[x], FALSE);
		(void)printf("codec 0x%08" PRIx32 ": decoder %s\n", (UINT32)flags[x],
		             decoder ? "yes" : "no");
	}
	if (g_encoderChecks != 0)
	{
		(void)fprintf(stderr,
		              "asking which codecs this build decodes made encoders (%" PRIuz
		              " encoder checks)\n",
		              g_encoderChecks);
		return -1;
	}

	/* then a server's: the encoders, checked once */
	for (size_t x = 0; x < ARRAYSIZE(flags); x++)
	{
		const BOOL encoder = freerdp_codec_supported(nullptr, flags[x], TRUE);
		(void)printf("codec 0x%08" PRIx32 ": encoder %s\n", (UINT32)flags[x],
		             encoder ? "yes" : "no");
	}
	if (g_encoderChecks != 1)
	{
		(void)fprintf(stderr, "the encoders were checked %" PRIuz " times, not once\n",
		              g_encoderChecks);
		return -1;
	}

	if (g_loud != 0)
	{
		(void)fprintf(stderr,
		              "the codec check logged %" PRIuz " warnings or errors, the first: %s\n",
		              g_loud, g_first);
		return -1;
	}
	return 0;
}
