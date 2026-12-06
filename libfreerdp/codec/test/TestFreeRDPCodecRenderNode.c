/**
 * FreeRDP: A Remote Desktop Protocol Implementation
 * VA-API on a host without a GPU: every VA-API row says so, before any form limit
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
#include <stdlib.h>
#include <string.h>

#include <winpr/path.h>

#include <freerdp/codec/decode_order.h>
#include <freerdp/codec/codec_system.h>

/* the words only (FREERDP_RENDER_NODE_NONE): the check itself is internal */
#include "../render_node.h"

#if defined(__linux__)
#include <unistd.h>
#endif

static int g_failures = 0;

#define CHECK(cond)                                                                        \
	do                                                                                     \
	{                                                                                      \
		if (!(cond))                                                                       \
		{                                                                                  \
			(void)fprintf(stderr, "%s:%d: check failed: %s\n", __FILE__, __LINE__, #cond); \
			g_failures++;                                                                  \
		}                                                                                  \
	} while (0)

#if defined(__linux__)

/* a VA-API row this build does not have: nothing to say about a GPU */
static BOOL not_built(const char* text)
{
	return strstr(text, "in this build") != nullptr;
}

/* An empty FREERDP_DRI_DIR: a host without a GPU. Every VA-API row of every form, encoders and
 * decoders, says "no GPU render node", never a form limit ("4:2:0 8-bit only") that would imply
 * a GPU. @return the rows that said it */
static size_t check_no_gpu(const FREERDP_CODEC_FORM* forms, size_t nforms)
{
	size_t said = 0;
	for (size_t f = 0; f < nforms; f++)
	{
		FREERDP_CODEC_PROBE_RESULT enc[32] = WINPR_C_ARRAY_INIT;
		size_t n = freerdp_codec_encode_probe_form(&forms[f], enc, ARRAYSIZE(enc));
		for (size_t x = 0; (x < n) && (x < ARRAYSIZE(enc)); x++)
		{
			if (_stricmp(enc[x].backend, "VA-API") != 0)
				continue;
			(void)printf("no GPU: %s encode VA-API: %s\n", forms[f].name, enc[x].text);
			CHECK(!enc[x].takes);
			CHECK((strcmp(enc[x].text, FREERDP_RENDER_NODE_NONE) == 0) || not_built(enc[x].text));
			CHECK(strstr(enc[x].text, " only") == nullptr);
			if (strcmp(enc[x].text, FREERDP_RENDER_NODE_NONE) == 0)
				said++;
		}

		FREERDP_DECODE_PROBE_RESULT dec[32] = WINPR_C_ARRAY_INIT;
		n = freerdp_codec_decode_probe_form(&forms[f], dec, ARRAYSIZE(dec));
		for (size_t x = 0; (x < n) && (x < ARRAYSIZE(dec)); x++)
		{
			if (dec[x].entry.id != FREERDP_DECODER_VAAPI)
				continue;
			(void)printf("no GPU: %s decode VA-API: %s\n", forms[f].name, dec[x].text);
			CHECK(!dec[x].takes);
			CHECK((strcmp(dec[x].text, FREERDP_RENDER_NODE_NONE) == 0) || not_built(dec[x].text));
			CHECK(strstr(dec[x].text, " only") == nullptr);
			if (strcmp(dec[x].text, FREERDP_RENDER_NODE_NONE) == 0)
				said++;
		}

		/* the overlay's and the server's answer: the hardware round names it too */
		FREERDP_CODEC_ROUND_ANSWER both[2] = WINPR_C_ARRAY_INIT;
		CHECK(freerdp_codec_form_rounds(&forms[f], FREERDP_CODEC_ENCODE, both));
		CHECK(!both[0].takes || (_stricmp(both[0].backend, "VA-API") != 0));
		CHECK(strstr(both[0].text, "VA-API: 4:2:0") == nullptr);
	}
	return said;
}

/* A render node there (a fake one): the device check passes, and a 4:4:4 form meets the form
 * limit of the VA-API encoders, as before: the device comes first, the form after it */
static void check_form_after_device(const FREERDP_CODEC_FORM* forms, size_t nforms)
{
	for (size_t f = 0; f < nforms; f++)
	{
		const FREERDP_VIDEO_PROFILE* p = &forms[f].profile;
		if ((p->chroma != 444) ||
		    ((p->codec != FREERDP_VIDEO_CODEC_HEVC) && (p->codec != FREERDP_VIDEO_CODEC_AV1)))
			continue;
		FREERDP_CODEC_PROBE_RESULT enc[32] = WINPR_C_ARRAY_INIT;
		const size_t n = freerdp_codec_encode_probe_form(&forms[f], enc, ARRAYSIZE(enc));
		for (size_t x = 0; (x < n) && (x < ARRAYSIZE(enc)); x++)
		{
			if ((_stricmp(enc[x].backend, "VA-API") != 0) || not_built(enc[x].text))
				continue;
			(void)printf("a node: %s encode VA-API: %s\n", forms[f].name, enc[x].text);
			CHECK(!enc[x].takes);
			CHECK(strcmp(enc[x].text, "4:2:0 8-bit only") == 0);
		}
	}
}

#endif

int TestFreeRDPCodecRenderNode(int argc, char* argv[])
{
	WINPR_UNUSED(argc);
	WINPR_UNUSED(argv);
#if defined(__linux__)
	const FREERDP_CODEC_FORM* forms = nullptr;
	const size_t nforms = freerdp_codec_forms(&forms);
	CHECK(forms && (nforms == 14));
	if (!forms)
		return -1;

	char* tmp = GetKnownPath(KNOWN_PATH_TEMP);
	CHECK(tmp != nullptr);
	if (!tmp)
		return -1;
	char dir[1024] = WINPR_C_ARRAY_INIT;
	(void)snprintf(dir, sizeof(dir), "%s/TestFreeRDPCodecRenderNode.XXXXXX", tmp);
	free(tmp);
	if (!mkdtemp(dir))
	{
		CHECK(FALSE);
		return -1;
	}

	/* an empty directory: no GPU */
	CHECK(setenv("FREERDP_DRI_DIR", dir, 1) == 0);
	const size_t said = check_no_gpu(forms, nforms);
	(void)printf("rows that said \"%s\": %zu\n", FREERDP_RENDER_NODE_NONE, said);

	/* a node: the form limits again */
	char node[1100] = WINPR_C_ARRAY_INIT;
	(void)snprintf(node, sizeof(node), "%s/renderD128", dir);
	FILE* fp = fopen(node, "w");
	CHECK(fp != nullptr);
	if (fp)
	{
		(void)fclose(fp);
		check_form_after_device(forms, nforms);
		(void)unlink(node);
	}

	(void)unsetenv("FREERDP_DRI_DIR");
	(void)rmdir(dir);
#else
	(void)printf("no DRM render nodes on this system: nothing to check\n");
#endif
	return (g_failures == 0) ? 0 : -1;
}
